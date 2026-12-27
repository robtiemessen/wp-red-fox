/*
 * wp_red_fox: native fast paths for WordPress core functions.
 *
 * WordPress is loaded unmodified. When one of its files has been compiled, known
 * functions in it keep their op_array (so reflection, backtraces and direct calls
 * work as before), but their first body opcode is replaced by a private one that
 * lands in wrf_dispatch(). The C handler either produces the return value or
 * declines, in which case the original opcode runs and PHP continues as usual.
 *
 * Rules the handlers follow:
 *   - never call user code. If a plugin callback would run, decline.
 *   - decline before causing any side effect.
 *   - only run if the source of the function, and of every function whose behaviour
 *     was folded into the handler, matches a known fingerprint.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif
#include "php.h"
#include "php_ini.h"
#include "SAPI.h"
#include "ext/standard/info.h"
#include "ext/standard/html.h"
#include "ext/standard/sha1.h"
#include "zend_extensions.h"
#include "zend_observer.h"
#include "zend_vm.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include "wrf_text.h"
#include "wrf_cache.h"
#include "wrf_guard.h"
#include "fingerprints.h"

#define WRF_VERSION "0.2.0"

#if PHP_VERSION_ID < 80600 || PHP_VERSION_ID >= 80700
# error "wp_red_fox patches opcodes and is only verified against PHP 8.6"
#endif
#if ZEND_USE_ABS_CONST_ADDR || ZEND_USE_ABS_JMP_ADDR
# error "wp_red_fox requires a 64-bit build"
#endif

typedef bool (*wrf_fn)(zend_execute_data *execute_data, zval *rv);

/* F(id, php name, file, handler, dependencies) */
#define D(x) (1u << WRF_##x)
#define DEPS_ESC (D(check_utf8) | D(specialchars) | D(normalize) | D(ent_named) | D(ent_dec) | D(ent_hex) \
	| D(valid_unicode) | D(canonical_charset) | D(apply_filters))
#define WRF_FUNCTIONS(F) \
	F(apply_filters,     "apply_filters",                 "plugin.php",      h_apply_filters, 0) \
	F(do_action,         "do_action",                     "plugin.php",      h_do_action, 0) \
	F(check_utf8,        "wp_check_invalid_utf8",         "formatting.php",  h_check_utf8, 0) \
	F(specialchars,      "_wp_specialchars",              "formatting.php",  h_specialchars, DEPS_ESC) \
	F(esc_html,          "esc_html",                      "formatting.php",  h_esc_html, DEPS_ESC) \
	F(esc_attr,          "esc_attr",                      "formatting.php",  h_esc_attr, DEPS_ESC) \
	F(sanitize_key,      "sanitize_key",                  "formatting.php",  h_sanitize_key, D(apply_filters)) \
	F(uri_encode,        "utf8_uri_encode",               "formatting.php",  h_uri_encode, 0) \
	F(pushpop,           "_wptexturize_pushpop_element",  "formatting.php",  h_pushpop, 0) \
	F(is_serialized,     "is_serialized",                 "functions.php",   h_is_serialized, 0) \
	F(maybe_unserialize, "maybe_unserialize",             "functions.php",   h_maybe_unserialize, D(is_serialized)) \
	F(array_get,         "_wp_array_get",                 "functions.php",   h_array_get, 0) \
	F(numeric_array,     "wp_is_numeric_array",           "functions.php",   h_numeric_array, 0) \
	F(absint,            "absint",                        "load.php",        h_absint, 0) \
	F(block_support,     "block_has_support",             "blocks.php",      h_block_support, D(array_get)) \
	/* fingerprint only: folded into the handlers above */ \
	F(normalize,         "wp_kses_normalize_entities",    "kses.php",        NULL, 0) \
	F(ent_named,         "wp_kses_named_entities",        "kses.php",        NULL, 0) \
	F(ent_dec,           "wp_kses_normalize_entities2",   "kses.php",        NULL, 0) \
	F(ent_hex,           "wp_kses_normalize_entities3",   "kses.php",        NULL, 0) \
	F(valid_unicode,     "valid_unicode",                 "kses.php",        NULL, 0) \
	F(canonical_charset, "_canonical_charset",            "functions.php",   NULL, 0)

enum {
#define F(id, ...) WRF_##id,
	WRF_FUNCTIONS(F)
#undef F
	WRF_COUNT
};

typedef struct { const char *name; size_t len; const char *file; wrf_fn fn; uint32_t need; const char *sha1; } wrf_def;

/* Result of hashing a function's source, kept for the life of the process. */
typedef struct {
	zend_ulong path; time_t mtime; off_t size; ino_t ino;
	uint32_t from, to; bool known, match;
} wrf_seen;

typedef struct { zend_op_array *orig; uint8_t opcode; zend_ulong hits, declined, mismatches; } wrf_slot;

enum { MODE_OFF, MODE_ON, MODE_VERIFY };

ZEND_BEGIN_MODULE_GLOBALS(wp_red_fox)
	char *mode_ini, *disable_ini;
	bool log;
	char *cache_file;
	zend_long cache_size;
	zend_long memo_size;
	char *no_php;
	int mode;
	const char *inactive;            /* why nothing is patched this request */
	uint32_t ok, active, disabled;   /* bit sets over WRF_* */
	bool utf8, dry;
	zend_op_array *check_utf8;
	wrf_slot slot[WRF_COUNT];
	wrf_seen seen[WRF_COUNT];
ZEND_END_MODULE_GLOBALS(wp_red_fox)

ZEND_DECLARE_MODULE_GLOBALS(wp_red_fox)
#define G(v) ZEND_MODULE_GLOBALS_ACCESSOR(wp_red_fox, v)
#if defined(ZTS) && defined(COMPILE_DL_WP_RED_FOX)
ZEND_TSRMLS_CACHE_DEFINE()
#endif

/* Interned at startup so lookups never hash. */
#define WRF_NAMES(N) N(wp_filter) N(wp_filters) N(wp_actions) N(all) N(esc_html) N(attribute_escape) N(sanitize_key) \
	N(pre_option) N(pre_option_blog_charset) N(option_blog_charset) N(_wp_switched_stack) \
	N(allowedentitynames) N(is_utf8) N(supports) N(callbacks) N(function)
#define N(n) static zend_string *s_##n;
WRF_NAMES(N)
#undef N

/* ------------------------------------------------------------------ helpers */

#define ARG(i) ZEND_CALL_VAR_NUM(execute_data, i)

static zend_always_inline zval *global_array(zend_string *name)
{
	zval *z = zend_hash_find_known_hash(&EG(symbol_table), name);
	if (!z) return NULL;
	ZVAL_DEINDIRECT(z);
	ZVAL_DEREF(z);
	return Z_TYPE_P(z) == IS_ARRAY ? z : NULL;
}

static zend_always_inline bool is_set(zval *z)
{
	if (!z) return false;
	ZVAL_DEREF(z);
	return Z_TYPE_P(z) > IS_NULL;
}

/* True when running the hook would call nothing at all. */
static zend_always_inline bool hook_idle(HashTable *hooks, zend_string *name)
{
	return !is_set(zend_symtable_find(hooks, name)) && !is_set(zend_hash_find_known_hash(hooks, s_all));
}

/* $counter[ $name ]++ exactly as apply_filters()/do_action() do it.
 * check=true only tests whether that is possible. */
static zend_always_inline bool bump(zval *counter, zend_string *name, bool check)
{
	if (!check) SEPARATE_ARRAY(counter);
	zval *n = zend_symtable_find(Z_ARRVAL_P(counter), name);
	if (n) ZVAL_DEREF(n);
	if (n && Z_TYPE_P(n) > IS_NULL) {
		if (Z_TYPE_P(n) != IS_LONG || Z_LVAL_P(n) == ZEND_LONG_MAX) return false;
		if (!check) Z_LVAL_P(n)++;
	} else if (!check) {
		zval one;
		ZVAL_LONG(&one, 1);
		if (n) ZVAL_COPY_VALUE(n, &one);
		else zend_symtable_update(Z_ARRVAL_P(counter), name, &one);
	}
	return true;
}

/* Does everything apply_filters( $name, ... ) would do for an idle hook, or returns
 * false having done nothing. */
static zend_always_inline bool idle_hook(zend_string *counter_name, zend_string *name)
{
	zval *hooks = global_array(s_wp_filter), *counter = global_array(counter_name);
	if (!hooks || !counter || !hook_idle(Z_ARRVAL_P(hooks), name) || !bump(counter, name, true)) return false;
	if (!G(dry)) bump(counter, name, false);
	return true;
}

/* (string) cast for the types where it cannot reach user code or raise a warning. */
static zend_always_inline zend_string *cheap_string(zval *z)
{
	switch (Z_TYPE_P(z)) {
		case IS_STRING: return zend_string_copy(Z_STR_P(z));
		case IS_NULL: case IS_FALSE: return ZSTR_EMPTY_ALLOC();
		case IS_TRUE: return ZSTR_CHAR('1');
		case IS_LONG: return zend_long_to_str(Z_LVAL_P(z));
		default: return NULL;
	}
}

/* WordPress itself caches "is the site UTF-8" in a static of wp_check_invalid_utf8().
 * Read that instead of keeping our own; until PHP has set it, decline. */
static bool site_is_utf8(void)
{
	if (G(utf8)) return true;
	if (!G(check_utf8)) return false;
	HashTable *st = ZEND_MAP_PTR_GET(G(check_utf8)->static_variables_ptr);
	zval *z = st ? zend_hash_find_known_hash(st, s_is_utf8) : NULL;
	if (!z) return false;
	ZVAL_DEREF(z);
	return G(utf8) = Z_TYPE_P(z) == IS_TRUE;
}

/* WordPress itself hooks _wp_specialchars() and _canonical_charset() here, and neither changes
 * the fact that a UTF-8 site stays UTF-8. Anything else on the hook is a plugin's. */
static bool only_core_charset_filters(zval *hook)
{
	if (!is_set(hook)) return true;
	ZVAL_DEREF(hook);
	if (Z_TYPE_P(hook) != IS_OBJECT || !zend_string_equals_literal(Z_OBJCE_P(hook)->name, "WP_Hook")) return false;
	zend_property_info *pi = zend_hash_find_ptr(&Z_OBJCE_P(hook)->properties_info, s_callbacks);
	if (!pi || (pi->flags & (ZEND_ACC_STATIC | ZEND_ACC_VIRTUAL))) return false;
	zval *all = OBJ_PROP(Z_OBJ_P(hook), pi->offset), *prio, *cb;
	ZVAL_DEREF(all);
	if (Z_TYPE_P(all) != IS_ARRAY) return false;
	ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(all), prio) {
		ZVAL_DEREF(prio);
		if (Z_TYPE_P(prio) != IS_ARRAY) return false;
		ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(prio), cb) {
			ZVAL_DEREF(cb);
			zval *f = Z_TYPE_P(cb) == IS_ARRAY ? zend_hash_find_known_hash(Z_ARRVAL_P(cb), s_function) : NULL;
			if (!f) return false;
			ZVAL_DEREF(f);
			if (Z_TYPE_P(f) != IS_STRING || (!zend_string_equals_literal(Z_STR_P(f), "_wp_specialchars")
			 && !zend_string_equals_literal(Z_STR_P(f), "_canonical_charset"))) return false;
		} ZEND_HASH_FOREACH_END();
	} ZEND_HASH_FOREACH_END();
	return true;
}

/* _wp_specialchars() asks get_option( 'blog_charset' ) on every call. The answer is the
 * cached one unless somebody filters it or another multisite blog is active. */
static bool charset_is_utf8(void)
{
	if (!site_is_utf8()) return false;
	zval *hooks = global_array(s_wp_filter), *sw = global_array(s__wp_switched_stack);
	if (!hooks || (sw && zend_hash_num_elements(Z_ARRVAL_P(sw)))) return false;
	HashTable *h = Z_ARRVAL_P(hooks);
	return !is_set(zend_hash_find_known_hash(h, s_all))
		&& !is_set(zend_hash_find_known_hash(h, s_pre_option))
		&& !is_set(zend_hash_find_known_hash(h, s_pre_option_blog_charset))
		&& only_core_charset_filters(zend_hash_find_known_hash(h, s_option_blog_charset));
}

/* Consumes nothing; returns a new reference or NULL to decline. */
static zend_string *specialchars(zend_string *text, int quotes, bool double_encode)
{
	if (!wrf_has_special(ZSTR_VAL(text), ZSTR_LEN(text))) return zend_string_copy(text);
	if (!charset_is_utf8()) return NULL;
	zend_string *in;
	if (double_encode) {
		in = zend_string_copy(text);
	} else {
		zval *names = global_array(s_allowedentitynames);
		if (!names) return NULL;
		in = wrf_normalize_entities(text, Z_ARRVAL_P(names));
	}
	zend_string *out = php_escape_html_entities_ex((unsigned char *) ZSTR_VAL(in), ZSTR_LEN(in),
		0, quotes, "UTF-8", double_encode, 0);
	zend_string_release(in);
	return out;
}

/* ----------------------------------------------------------------- handlers */

static bool h_apply_filters(zend_execute_data *execute_data, zval *rv)
{
	zval *name = ARG(0), *value = ARG(1);
	if (EXPECTED(Z_TYPE_P(name) == IS_STRING) && idle_hook(s_wp_filters, Z_STR_P(name))) {
		if (Z_ISREF_P(value) || G(dry)) {
			ZVAL_COPY_DEREF(rv, value);
		} else {
			ZVAL_COPY_VALUE(rv, value); /* move, as RETURN does for a CV */
			ZVAL_NULL(value);
		}
		return true;
	}
	return false;
}

static bool h_do_action(zend_execute_data *execute_data, zval *rv)
{
	zval *name = ARG(0);
	ZVAL_NULL(rv);
	return Z_TYPE_P(name) == IS_STRING && idle_hook(s_wp_actions, Z_STR_P(name));
}

static bool h_check_utf8(zend_execute_data *execute_data, zval *rv)
{
	zend_string *s = cheap_string(ARG(0));
	if (!s) return false;
	if (ZSTR_LEN(s) == 0 || (site_is_utf8() && wrf_utf8_valid(ZSTR_VAL(s), ZSTR_LEN(s)))) {
		ZVAL_STR(rv, s);
		return true;
	}
	zend_string_release(s);
	return false;
}

static bool h_specialchars(zend_execute_data *execute_data, zval *rv)
{
	zval *q = ARG(1), *cs = ARG(2), *de = ARG(3);
	if (Z_TYPE_P(q) != IS_LONG || Z_TYPE_P(cs) != IS_FALSE || (Z_TYPE_P(de) != IS_FALSE && Z_TYPE_P(de) != IS_TRUE)) return false;
	if (Z_LVAL_P(q) != ENT_QUOTES && Z_LVAL_P(q) != ENT_COMPAT && Z_LVAL_P(q) != ENT_NOQUOTES) return false;
	zend_string *s = cheap_string(ARG(0)), *out;
	if (!s) return false;
	out = specialchars(s, (int) Z_LVAL_P(q), Z_TYPE_P(de) == IS_TRUE);
	zend_string_release(s);
	if (!out) return false;
	ZVAL_STR(rv, out);
	return true;
}

static bool esc(zend_execute_data *execute_data, zval *rv, zend_string *hook)
{
	zend_string *s = cheap_string(ARG(0)), *out;
	if (!s) return false;
	if (ZSTR_LEN(s) == 0) out = ZSTR_EMPTY_ALLOC();
	else if (!site_is_utf8()) out = NULL;
	else if (!wrf_utf8_valid(ZSTR_VAL(s), ZSTR_LEN(s))) out = ZSTR_EMPTY_ALLOC();
	else out = specialchars(s, ENT_QUOTES, false);
	zend_string_release(s);
	if (!out) return false;
	if (!idle_hook(s_wp_filters, hook)) {
		zend_string_release(out);
		return false;
	}
	ZVAL_STR(rv, out);
	return true;
}

static bool h_esc_html(zend_execute_data *execute_data, zval *rv) { return esc(execute_data, rv, s_esc_html); }
static bool h_esc_attr(zend_execute_data *execute_data, zval *rv) { return esc(execute_data, rv, s_attribute_escape); }

static bool h_sanitize_key(zend_execute_data *execute_data, zval *rv)
{
	zval *key = ARG(0);
	if (Z_TYPE_P(key) == IS_NULL) return false;
	zend_string *s = cheap_string(key);
	if (!s) return false;
	if (!idle_hook(s_wp_filters, s_sanitize_key)) {
		zend_string_release(s);
		return false;
	}
	ZVAL_STR(rv, wrf_sanitize_key(s));
	zend_string_release(s);
	return true;
}

static bool h_uri_encode(zend_execute_data *execute_data, zval *rv)
{
	zval *s = ARG(0), *n = ARG(1), *a = ARG(2);
	if (Z_TYPE_P(s) != IS_STRING || Z_TYPE_P(n) != IS_LONG || (Z_TYPE_P(a) != IS_FALSE && Z_TYPE_P(a) != IS_TRUE)) return false;
	ZVAL_STR(rv, wrf_utf8_uri_encode(Z_STR_P(s), Z_LVAL_P(n), Z_TYPE_P(a) == IS_TRUE));
	return true;
}

/* Handles tags that are not in $disabled_elements; changing the stack is left to PHP. */
static bool h_pushpop(zend_execute_data *execute_data, zval *rv)
{
	zval *text = ARG(0), *stack = ARG(1), *disabled = ARG(2), *z;
	ZVAL_DEREF(stack);
	if (Z_TYPE_P(text) != IS_STRING || Z_TYPE_P(stack) != IS_ARRAY || Z_TYPE_P(disabled) != IS_ARRAY) return false;
	const char *s = Z_STRVAL_P(text);
	zend_long n = (zend_long) Z_STRLEN_P(text), off, end;
	ZVAL_NULL(rv);
	if (n > 1 && s[1] != '/') off = 1;
	else if (zend_hash_num_elements(Z_ARRVAL_P(stack)) == 0) return true;
	else off = 2;
	const char *space = memchr(s, ' ', n);
	/* substr( $text, $off, $space - $off ), where a missing space means length -1 */
	zend_long len = space ? (space - s) - off : -1;
	if (off > n) off = n;
	end = len < 0 ? n + len : off + len;
	if (end > n) end = n;
	len = end > off ? end - off : 0;
	ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(disabled), z) {
		ZVAL_DEREF(z);
		if (Z_TYPE_P(z) == IS_STRING && Z_STRLEN_P(z) == (size_t) len && !memcmp(Z_STRVAL_P(z), s + off, len)) return false;
	} ZEND_HASH_FOREACH_END();
	return true;
}

static bool h_is_serialized(zend_execute_data *execute_data, zval *rv)
{
	zval *data = ARG(0), *strict = ARG(1);
	if (Z_TYPE_P(strict) != IS_TRUE && Z_TYPE_P(strict) != IS_FALSE) return false;
	ZVAL_BOOL(rv, Z_TYPE_P(data) == IS_STRING && wrf_is_serialized(Z_STR_P(data), Z_TYPE_P(strict) == IS_TRUE));
	return true;
}

static bool h_maybe_unserialize(zend_execute_data *execute_data, zval *rv)
{
	zval *data = ARG(0);
	/* unserialize() may autoload and wake objects: PHP's job. */
	if (Z_TYPE_P(data) == IS_STRING && wrf_is_serialized(Z_STR_P(data), true)) return false;
	ZVAL_COPY_DEREF(rv, data);
	return true;
}

static zval *array_get(zval *in, HashTable *path, zval *fallback)
{
	zval *k;
	if (zend_hash_num_elements(path) == 0) return fallback;
	ZEND_HASH_FOREACH_VAL(path, k) {
		ZVAL_DEREF(k);
		ZVAL_DEREF(in);
		if (Z_TYPE_P(in) != IS_ARRAY) return fallback;
		if (Z_TYPE_P(k) == IS_STRING) in = zend_symtable_find(Z_ARRVAL_P(in), Z_STR_P(k));
		else if (Z_TYPE_P(k) == IS_LONG) in = zend_hash_index_find(Z_ARRVAL_P(in), Z_LVAL_P(k));
		else return fallback;
		if (!in) return fallback;
	} ZEND_HASH_FOREACH_END();
	return in;
}

static bool h_array_get(zend_execute_data *execute_data, zval *rv)
{
	zval *path = ARG(1), *fallback = ARG(2);
	zval *r = Z_TYPE_P(path) == IS_ARRAY ? array_get(ARG(0), Z_ARRVAL_P(path), fallback) : fallback;
	ZVAL_COPY_DEREF(rv, r);
	return true;
}

static bool h_numeric_array(zend_execute_data *execute_data, zval *rv)
{
	zval *a = ARG(0);
	zend_string *k;
	ZVAL_FALSE(rv);
	if (Z_TYPE_P(a) != IS_ARRAY) return true;
	if (!HT_IS_PACKED(Z_ARRVAL_P(a))) {
		ZEND_HASH_MAP_FOREACH_STR_KEY(Z_ARRVAL_P(a), k) {
			if (k) return true;
		} ZEND_HASH_FOREACH_END();
	}
	ZVAL_TRUE(rv);
	return true;
}

static bool h_absint(zend_execute_data *execute_data, zval *rv)
{
	zval *v = ARG(0);
	zend_long n = 0;
	switch (Z_TYPE_P(v)) {
		case IS_LONG: n = Z_LVAL_P(v); break;
		case IS_NULL: case IS_FALSE: break;
		case IS_TRUE: n = 1; break;
		case IS_STRING: { /* plain decimal strings only */
			const char *s = Z_STRVAL_P(v);
			size_t l = Z_STRLEN_P(v), i = l && *s == '-';
			if (l - i > 18 || l == i) return false;
			for (; i < l; i++) {
				if (s[i] < '0' || s[i] > '9') return false;
				n = n * 10 + (s[i] - '0');
			}
			break;
		}
		default: return false;
	}
	ZVAL_LONG(rv, n == ZEND_LONG_MIN ? ZEND_LONG_MAX : n < 0 ? -n : n);
	return true;
}

static bool h_block_support(zend_execute_data *execute_data, zval *rv)
{
	zval *type = ARG(0), *feature = ARG(1), *r = ARG(2);
	if (Z_TYPE_P(type) == IS_OBJECT) {
		zend_class_entry *ce = Z_OBJCE_P(type);
		while (ce && !zend_string_equals_literal(ce->name, "WP_Block_Type")) ce = ce->parent;
		if (ce) {
			zend_property_info *pi = zend_hash_find_ptr(&ce->properties_info, s_supports);
			if (!pi || (pi->flags & (ZEND_ACC_STATIC | ZEND_ACC_VIRTUAL)) || !(pi->flags & ZEND_ACC_PUBLIC) || pi->hooks) return false;
			zval *sup = OBJ_PROP(Z_OBJ_P(type), pi->offset);
			if (Z_TYPE_P(sup) == IS_UNDEF) return false; /* __get() */
			ZVAL_DEREF(sup);
			if (Z_TYPE_P(feature) == IS_ARRAY && zend_hash_num_elements(Z_ARRVAL_P(feature)) == 1) {
				feature = zend_hash_index_find(Z_ARRVAL_P(feature), 0);
				if (!feature) return false;
				ZVAL_DEREF(feature);
			}
			if (Z_TYPE_P(feature) == IS_ARRAY) {
				r = array_get(sup, Z_ARRVAL_P(feature), r);
			} else {
				if (Z_TYPE_P(feature) != IS_STRING) return false;
				if (Z_TYPE_P(sup) == IS_ARRAY) {
					zval *f = zend_symtable_find(Z_ARRVAL_P(sup), Z_STR_P(feature));
					if (is_set(f)) r = f;
				} else if (Z_TYPE_P(sup) > IS_FALSE) {
					return false;
				}
			}
		}
	}
	ZVAL_DEREF(r);
	ZVAL_BOOL(rv, Z_TYPE_P(r) == IS_TRUE || Z_TYPE_P(r) == IS_ARRAY);
	return true;
}

/* ----------------------------------------------------------------- dispatch */

static const wrf_def defs[WRF_COUNT] = {
#define F(id, name, file, fn, need) { name, sizeof(name) - 1, file, fn, need, SHA_##id },
	WRF_FUNCTIONS(F)
#undef F
};

/* Private opcodes, counted down from 255. PHP's own end at ZEND_VM_LAST_OPCODE. */
#define SLOT_OPCODE(i) ((uint8_t) (255 - (i)))
ZEND_STATIC_ASSERT(255 - WRF_COUNT > ZEND_VM_LAST_OPCODE, "not enough free opcodes");
ZEND_STATIC_ASSERT(WRF_COUNT <= 32, "bit sets are 32 bits wide");

static bool verify(zend_execute_data *execute_data, int i, zval *rv)
{
	wrf_slot *slot = &G(slot)[i];
	zval native, args[8];
	uint32_t n = MIN(ZEND_CALL_NUM_ARGS(execute_data), EX(func)->common.num_args);

	ZVAL_UNDEF(&native);
	for (uint32_t a = 0; a < n; a++) ZVAL_COPY_VALUE(&args[a], ARG(a));
	G(dry) = true;
	bool done = defs[i].fn(execute_data, &native);
	G(dry) = false;
	if (!done) return false;

	ZVAL_UNDEF(rv);
	zend_call_known_function((zend_function *) slot->orig, NULL, NULL, rv, n, args, NULL);
	if (!EG(exception) && !zend_is_identical(&native, rv)) {
		slot->mismatches++;
		php_error_docref(NULL, E_WARNING, "%s() returned a different result than PHP; using PHP's", defs[i].name);
	}
	zval_ptr_dtor(&native);
	return true;
}

static int wrf_dispatch(zend_execute_data *execute_data)
{
	int i = 255 - EX(opline)->opcode;
	wrf_slot *slot = &G(slot)[i];
	zval rv;

	if (EXPECTED((G(ok) & defs[i].need) == defs[i].need)
	 && (EXPECTED(G(mode) == MODE_ON) ? defs[i].fn(execute_data, &rv) : verify(execute_data, i, &rv))) {
		slot->hits++;
		if (UNEXPECTED(EG(exception))) {
			zval_ptr_dtor(&rv);
			return ZEND_USER_OPCODE_CONTINUE;
		}
		if (EX(return_value)) ZVAL_COPY_VALUE(EX(return_value), &rv);
		else zval_ptr_dtor(&rv);
		return ZEND_USER_OPCODE_RETURN;
	}
	slot->declined++;
	return ZEND_USER_OPCODE_DISPATCH_TO | slot->opcode;
}

/* ----------------------------------------------------------------- patching */

/* Hashes lines from..to of a file. */
static bool hash_lines(const char *path, size_t size, uint32_t from, uint32_t to, char hex[41])
{
	bool ok = false;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	char *buf = emalloc(size + 1);
	size_t got = 0;
	ssize_t r;
	while (got < size && (r = read(fd, buf + got, size - got)) > 0) got += r;
	close(fd);
	if (got == size && from > 0 && to >= from) {
		const char *p = buf, *e = buf + size, *start = NULL;
		for (uint32_t line = 1; p && p < e; line++) {
			if (line == from) start = p;
			p = memchr(p, '\n', e - p);
			if (p) p++;
			if (line == to && start) {
				PHP_SHA1_CTX c;
				unsigned char d[20];
				PHP_SHA1Init(&c);
				PHP_SHA1Update(&c, (const unsigned char *) start, (p ? p : e) - start);
				PHP_SHA1Final(d, &c);
				make_sha1_digest(hex, d);
				ok = true;
				break;
			}
		}
	}
	efree(buf);
	return ok;
}

static bool known_source(int i, const zend_op_array *op, const struct stat *st)
{
	wrf_seen *s = &G(seen)[i];
	zend_ulong path = zend_string_hash_val(op->filename);
	if (!s->known || s->path != path || s->mtime != st->st_mtime || s->size != st->st_size || s->ino != st->st_ino
	 || s->from != op->line_start || s->to != op->line_end) {
		char hex[41];
		s->match = hash_lines(ZSTR_VAL(op->filename), st->st_size, op->line_start, op->line_end, hex)
			&& !strcmp(hex, defs[i].sha1);
		s->path = path; s->mtime = st->st_mtime; s->size = st->st_size; s->ino = st->st_ino;
		s->from = op->line_start; s->to = op->line_end;
		s->known = true;
		if (!s->match && G(log)) {
			php_log_err_with_severity("wp_red_fox: source of a known function changed, leaving it to PHP:", LOG_NOTICE);
			php_log_err_with_severity(defs[i].name, LOG_NOTICE);
		}
	}
	return s->match;
}

/* Request-lifetime copy with its own opcodes and literals. */
static zend_op_array *copy_op_array(const zend_op_array *src)
{
	size_t ops = sizeof(zend_op) * src->last, lits = sizeof(zval) * src->last_literal;
	zend_op_array *dst = zend_arena_alloc(&CG(arena), sizeof(zend_op_array));
	char *mem = zend_arena_alloc(&CG(arena), ZEND_MM_ALIGNED_SIZE_EX(ops, 16) + lits);

	*dst = *src;
	dst->opcodes = (zend_op *) mem;
	memcpy(dst->opcodes, src->opcodes, ops);
	if (lits) {
		dst->literals = (zval *) (mem + ZEND_MM_ALIGNED_SIZE_EX(ops, 16));
		memcpy(dst->literals, src->literals, lits);
	}
	/* Jumps are relative to their opline and stay valid; constants must be rebased. */
	for (uint32_t i = 0; i < src->last; i++) {
		const zend_op *from = &src->opcodes[i];
		zend_op *to = &dst->opcodes[i];
#define REBASE(op) if (from->op##_type == IS_CONST) { \
			zval *lit = dst->literals + (RT_CONSTANT(from, from->op) - src->literals); \
			to->op.constant = (uint32_t) ((char *) lit - (char *) to); }
		REBASE(op1)
		REBASE(op2)
#undef REBASE
	}
	return dst;
}

static void patch(int i, zval *entry, zend_op_array *op)
{
	uint32_t at = 0;
	while (at < op->last && (op->opcodes[at].opcode == ZEND_RECV || op->opcodes[at].opcode == ZEND_RECV_INIT)) at++;
	if (at != op->num_args || at >= op->last) return;

	wrf_slot *slot = &G(slot)[i];
	if (op->fn_flags & ZEND_ACC_IMMUTABLE) {
		/* Lives in OPcache's shared memory: never write there. */
		slot->orig = op;
		op = copy_op_array(op);
		Z_PTR_P(entry) = op;
	} else if (!op->refcount || *op->refcount == 1) {
		slot->orig = G(mode) == MODE_VERIFY ? copy_op_array(op) : NULL;
	} else {
		return;
	}
	zend_op *o = &op->opcodes[at];
	slot->opcode = o->opcode;
	o->opcode = ZEND_USER_OPCODE; /* picks the VM's trampoline into wrf_dispatch() */
	zend_vm_set_opcode_handler(o);
	o->opcode = SLOT_OPCODE(i);
	G(active) |= 1u << i;
}

static void scan(const zend_string *path)
{
	const char *slash = zend_memrchr(ZSTR_VAL(path), '/', ZSTR_LEN(path));
	static const char dir[] = "/wp-includes";
	if (!slash || (size_t) (slash - ZSTR_VAL(path)) < sizeof(dir) - 1 || memcmp(slash - (sizeof(dir) - 1), dir, sizeof(dir) - 1)) return;

	struct stat st;
	bool have_stat = false;
	for (int i = 0; i < WRF_COUNT; i++) {
		if ((G(ok) & (1u << i)) || strcmp(slash + 1, defs[i].file)) continue;
		zval *entry = zend_hash_str_find(CG(function_table), defs[i].name, defs[i].len);
		if (!entry || Z_FUNC_P(entry)->type != ZEND_USER_FUNCTION) continue;
		zend_op_array *op = &Z_FUNC_P(entry)->op_array;
		if (!op->filename || !zend_string_equals(op->filename, path)) continue;
		if (!have_stat && stat(ZSTR_VAL(path), &st)) return;
		have_stat = true;
		if (!known_source(i, op, &st)) continue;
		G(ok) |= 1u << i;
		if (i == WRF_check_utf8) G(check_utf8) = op; /* shares its statics with the copy */
		if (defs[i].fn && !(G(disabled) & (1u << i))) patch(i, entry, op);
	}
}

static zend_op_array *(*prev_compile_file)(zend_file_handle *, int);

static zend_op_array *wrf_compile_file(zend_file_handle *fh, int type)
{
	if (wrf_guard_refuses(fh, type)) return NULL;
	zend_op_array *op = prev_compile_file(fh, type);
	if (op && !G(inactive) && op->filename && !EG(exception)) scan(op->filename);
	return op;
}

/* ------------------------------------------------------------------- module */

PHP_INI_BEGIN()
	STD_PHP_INI_ENTRY("wp_red_fox.mode", "on", PHP_INI_SYSTEM, OnUpdateString, mode_ini, zend_wp_red_fox_globals, wp_red_fox_globals)
	STD_PHP_INI_ENTRY("wp_red_fox.disable", "", PHP_INI_SYSTEM, OnUpdateString, disable_ini, zend_wp_red_fox_globals, wp_red_fox_globals)
	STD_PHP_INI_BOOLEAN("wp_red_fox.log", "0", PHP_INI_SYSTEM, OnUpdateBool, log, zend_wp_red_fox_globals, wp_red_fox_globals)
	STD_PHP_INI_ENTRY("wp_red_fox.cache_file", "", PHP_INI_SYSTEM, OnUpdateString, cache_file, zend_wp_red_fox_globals, wp_red_fox_globals)
	STD_PHP_INI_ENTRY("wp_red_fox.cache_size", "64M", PHP_INI_SYSTEM, OnUpdateLong, cache_size, zend_wp_red_fox_globals, wp_red_fox_globals)
	STD_PHP_INI_ENTRY("wp_red_fox.memo_size", "8M", PHP_INI_SYSTEM, OnUpdateLong, memo_size, zend_wp_red_fox_globals, wp_red_fox_globals)
	STD_PHP_INI_ENTRY("wp_red_fox.no_php", "", PHP_INI_SYSTEM, OnUpdateString, no_php, zend_wp_red_fox_globals, wp_red_fox_globals)
PHP_INI_END()

static bool in_list(const char *list, const char *name, size_t len)
{
	for (const char *p = list; p && *p; ) {
		p += strspn(p, ", \t");
		size_t n = strcspn(p, ", \t");
		if (n == len && !strncasecmp(p, name, n)) return true;
		p += n;
	}
	return false;
}

static const char *reason_inactive(void)
{
	if (G(mode) == MODE_OFF) return "disabled by wp_red_fox.mode";
	if (ZEND_OBSERVER_ENABLED) return "a tracing extension is observing function calls";
	const char *x = zend_ini_string_ex(ZEND_STRL("xdebug.mode"), 0, NULL);
	if (x && *x && strcmp(x, "off")) return "Xdebug is active";
	const char *jit = zend_ini_string_ex(ZEND_STRL("opcache.jit"), 0, NULL);
	if (jit && *jit && !in_list("0 off no disable", jit, strlen(jit))
	 && zend_ini_long(ZEND_STRL("opcache.jit_buffer_size"), 0) != 0) return "the OPcache JIT is enabled";
	return NULL;
}

static PHP_MINIT_FUNCTION(wp_red_fox)
{
	REGISTER_INI_ENTRIES();
	wrf_cache_config(G(cache_file), G(cache_size), G(memo_size));
	wrf_guard_config(G(no_php));
#define N(n) s_##n = zend_string_init_interned(#n, sizeof(#n) - 1, 1); zend_string_hash_val(s_##n);
	WRF_NAMES(N)
#undef N
	for (int i = 0; i < WRF_COUNT; i++) {
		if (!defs[i].fn) continue;
		if (zend_get_user_opcode_handler(SLOT_OPCODE(i))) {
			php_error_docref(NULL, E_CORE_WARNING, "opcode %d is taken by another extension", SLOT_OPCODE(i));
			return FAILURE;
		}
		zend_set_user_opcode_handler(SLOT_OPCODE(i), wrf_dispatch);
	}
	return SUCCESS;
}

static PHP_MSHUTDOWN_FUNCTION(wp_red_fox)
{
	if (prev_compile_file && zend_compile_file == wrf_compile_file) zend_compile_file = prev_compile_file;
	wrf_cache_shutdown();
	wrf_guard_shutdown();
	UNREGISTER_INI_ENTRIES();
	return SUCCESS;
}

static PHP_RINIT_FUNCTION(wp_red_fox)
{
#if defined(ZTS) && defined(COMPILE_DL_WP_RED_FOX)
	ZEND_TSRMLS_CACHE_UPDATE();
#endif
	wrf_memo_rinit();
	wrf_guard_rinit();
	/* Installed here, not at startup, to sit outside OPcache's own hook. */
	if (!prev_compile_file) {
		prev_compile_file = zend_compile_file;
		zend_compile_file = wrf_compile_file;
	}
	const char *m = G(mode_ini) ? G(mode_ini) : "";
	G(mode) = in_list("verify", m, strlen(m)) ? MODE_VERIFY : in_list("on 1 yes true", m, strlen(m)) ? MODE_ON : MODE_OFF;
	G(inactive) = reason_inactive();
	G(ok) = G(active) = G(disabled) = 0;
	G(utf8) = G(dry) = false;
	G(check_utf8) = NULL;
	memset(G(slot), 0, sizeof(G(slot)));
	if (G(disable_ini) && *G(disable_ini)) {
		for (int i = 0; i < WRF_COUNT; i++) if (in_list(G(disable_ini), defs[i].name, defs[i].len)) G(disabled) |= 1u << i;
	}
	return SUCCESS;
}

static PHP_RSHUTDOWN_FUNCTION(wp_red_fox)
{
	if (G(log) && G(active)) {
		zend_ulong hits = 0, declined = 0, bad = 0;
		char line[256];
		for (int i = 0; i < WRF_COUNT; i++) {
			hits += G(slot)[i].hits; declined += G(slot)[i].declined; bad += G(slot)[i].mismatches;
		}
		snprintf(line, sizeof(line), "wp_red_fox: %d functions active, " ZEND_ULONG_FMT " calls native, " ZEND_ULONG_FMT " left to PHP, " ZEND_ULONG_FMT " mismatches",
			__builtin_popcount(G(active)), hits, declined, bad);
		php_log_err_with_severity(line, LOG_NOTICE);
	}
	return SUCCESS;
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_status, 0, 0, IS_ARRAY, 0)
ZEND_END_ARG_INFO()

/* What happened so far in this request. */
PHP_FUNCTION(wp_red_fox_status)
{
	zval fns, f;
	ZEND_PARSE_PARAMETERS_NONE();
	array_init(return_value);
	add_assoc_string(return_value, "version", WRF_VERSION);
	add_assoc_string(return_value, "mode", G(mode) == MODE_ON ? "on" : G(mode) == MODE_VERIFY ? "verify" : "off");
	if (G(inactive)) add_assoc_string(return_value, "inactive", G(inactive));
	array_init(&fns);
	for (int i = 0; i < WRF_COUNT; i++) {
		if (!defs[i].fn) continue;
		array_init(&f);
		add_assoc_bool(&f, "source_known", (G(ok) >> i) & 1);
		add_assoc_bool(&f, "active", ((G(active) >> i) & 1) && (G(ok) & defs[i].need) == defs[i].need);
		add_assoc_long(&f, "native", G(slot)[i].hits);
		add_assoc_long(&f, "php", G(slot)[i].declined);
		add_assoc_long(&f, "mismatches", G(slot)[i].mismatches);
		add_assoc_zval(&fns, defs[i].name, &f);
	}
	add_assoc_zval(return_value, "functions", &fns);
}

static PHP_MINFO_FUNCTION(wp_red_fox)
{
	php_info_print_table_start();
	php_info_print_table_row(2, "wp_red_fox", WRF_VERSION);
	php_info_print_table_row(2, "Fingerprints", "WordPress " WRF_WORDPRESS);
	php_info_print_table_row(2, "Status", G(inactive) ? G(inactive) : "active");
	php_info_print_table_end();
	DISPLAY_INI_ENTRIES();
}

static const zend_function_entry functions[] = {
	PHP_FE(wp_red_fox_status, arginfo_status)
	WRF_CACHE_FE
	PHP_FE_END
};

static PHP_GINIT_FUNCTION(wp_red_fox)
{
#if defined(ZTS) && defined(COMPILE_DL_WP_RED_FOX)
	ZEND_TSRMLS_CACHE_UPDATE();
#endif
	memset(wp_red_fox_globals, 0, sizeof(*wp_red_fox_globals));
}

zend_module_entry wp_red_fox_module_entry = {
	STANDARD_MODULE_HEADER, "wp_red_fox", functions,
	PHP_MINIT(wp_red_fox), PHP_MSHUTDOWN(wp_red_fox), PHP_RINIT(wp_red_fox), PHP_RSHUTDOWN(wp_red_fox), PHP_MINFO(wp_red_fox),
	WRF_VERSION, PHP_MODULE_GLOBALS(wp_red_fox), PHP_GINIT(wp_red_fox), NULL, NULL, STANDARD_MODULE_PROPERTIES_EX
};

#ifdef COMPILE_DL_WP_RED_FOX
ZEND_GET_MODULE(wp_red_fox)
#endif
