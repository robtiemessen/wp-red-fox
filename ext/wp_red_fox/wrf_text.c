#include "wrf_text.h"
#include "zend_smart_str.h"
#include "ext/standard/php_string.h"

/* Fixed-size inner loops without early exits so the compiler vectorizes them. */
bool wrf_has_special(const char *s, size_t n)
{
	const unsigned char *p = (const unsigned char *) s;
	while (n >= 32) {
		unsigned char hit = 0;
		for (int i = 0; i < 32; i++) {
			unsigned char c = p[i];
			hit |= (c == '&') | (c == '<') | (c == '>') | (c == '"') | (c == '\'');
		}
		if (hit) return true;
		p += 32; n -= 32;
	}
	for (; n; n--, p++) {
		if (*p == '&' || *p == '<' || *p == '>' || *p == '"' || *p == '\'') return true;
	}
	return false;
}

bool wrf_utf8_valid(const char *s, size_t n)
{
	const unsigned char *p = (const unsigned char *) s, *e = p + n;
	while (p < e) {
		while (e - p >= 32) {
			unsigned char hi = 0;
			for (int i = 0; i < 32; i++) hi |= p[i];
			if (hi & 0x80) break;
			p += 32;
		}
		while (p < e && *p < 0x80) p++;
		if (p == e) return true;
		/* Multi-byte run: stay here until the next ASCII byte. */
		while (p < e && *p >= 0x80) {
			unsigned char c = *p;
			size_t left = (size_t) (e - p);
#define CONT(i) ((p[i] & 0xC0) == 0x80)
			if (c >= 0xC2 && c <= 0xDF) {
				if (left < 2 || !CONT(1)) return false;
				p += 2;
			} else if ((c & 0xF0) == 0xE0) {
				if (left < 3 || !CONT(1) || !CONT(2)) return false;
				if (c == 0xE0 && p[1] < 0xA0) return false; /* overlong */
				if (c == 0xED && p[1] > 0x9F) return false; /* surrogate */
				p += 3;
			} else if (c >= 0xF0 && c <= 0xF4) {
				if (left < 4 || !CONT(1) || !CONT(2) || !CONT(3)) return false;
				if (c == 0xF0 && p[1] < 0x90) return false;
				if (c == 0xF4 && p[1] > 0x8F) return false;
				p += 4;
			} else {
				return false;
			}
#undef CONT
		}
	}
	return true;
}

static bool valid_unicode(zend_ulong i)
{
	return i == 0x9 || i == 0xA || i == 0xD || (i >= 0x20 && i <= 0xD7FF)
		|| (i >= 0xE000 && i <= 0xFFFD) || (i >= 0x10000 && i <= 0x10FFFF);
}

static inline bool is_digit(char c) { return c >= '0' && c <= '9'; }
static inline bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static inline int hexval(char c)
{
	if (is_digit(c)) return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

/* p points just past '&'. Emits the normalized entity and returns the byte after
 * ';', or returns NULL when WordPress's patterns would not match. */
static const char *entity(smart_str *out, const char *p, const char *e, HashTable *names)
{
	const char *start = p, *sig;
	if (p < e && *p == '#') {
		p++;
		if (p < e && (*p == 'x' || *p == 'X')) {
			/* 0*[1-9A-Fa-f][0-9A-Fa-f]{0,5}; */
			const char *digits = ++p;
			zend_ulong v = 0;
			while (p < e && *p == '0') p++;
			sig = p;
			while (p < e && hexval(*p) >= 0 && p - sig < 7) v = v * 16 + hexval(*p++);
			if (p == sig || p - sig > 6 || p == e || *p != ';') return NULL;
			if (valid_unicode(v)) {
				smart_str_appendl(out, "&#x", 3);
				smart_str_appendl(out, sig, p - sig + 1);
			} else {
				smart_str_appendl(out, "&amp;#x", 7);
				smart_str_appendl(out, digits, p - digits + 1);
			}
			return p + 1;
		}
		/* 0*[1-9][0-9]{0,6}; */
		const char *digits = p;
		zend_ulong v = 0;
		while (p < e && *p == '0') p++;
		sig = p;
		while (p < e && is_digit(*p) && p - sig < 8) v = v * 10 + (*p++ - '0');
		if (p == sig || p - sig > 7 || p == e || *p != ';') return NULL;
		if (valid_unicode(v)) {
			smart_str_appendl(out, "&#", 2);
			for (size_t k = p - sig; k < 3; k++) smart_str_appendc(out, '0');
			smart_str_appendl(out, sig, p - sig + 1);
		} else {
			smart_str_appendl(out, "&amp;#", 6);
			smart_str_appendl(out, digits, p - digits + 1);
		}
		return p + 1;
	}
	/* [A-Za-z]{2,8}[0-9]{0,2}; */
	while (p < e && is_alpha(*p) && p - start < 9) p++;
	if (p - start < 2 || p - start > 8) return NULL;
	sig = p;
	while (p < e && is_digit(*p) && p - sig < 3) p++;
	if (p - sig > 2 || p == e || *p != ';') return NULL;
	size_t len = p - start;
	zval *name;
	ZEND_HASH_FOREACH_VAL(names, name) {
		ZVAL_DEREF(name);
		if (Z_TYPE_P(name) == IS_STRING && zend_string_equals_cstr(Z_STR_P(name), start, len)) {
			smart_str_appendc(out, '&');
			smart_str_appendl(out, start, len + 1);
			return p + 1;
		}
	} ZEND_HASH_FOREACH_END();
	smart_str_appendl(out, "&amp;", 5);
	smart_str_appendl(out, start, len + 1);
	return p + 1;
}

zend_string *wrf_normalize_entities(zend_string *in, HashTable *names)
{
	const char *p = ZSTR_VAL(in), *e = p + ZSTR_LEN(in), *amp;
	if (!memchr(p, '&', e - p)) return zend_string_copy(in);
	smart_str out = {0};
	smart_str_alloc(&out, ZSTR_LEN(in) + 32, 0);
	while ((amp = memchr(p, '&', e - p))) {
		smart_str_appendl(&out, p, amp - p);
		p = amp + 1;
		const char *next = entity(&out, p, e, names);
		if (next) p = next;
		else smart_str_appendl(&out, "&amp;", 5);
	}
	smart_str_appendl(&out, p, e - p);
	return smart_str_extract(&out);
}

zend_string *wrf_sanitize_key(zend_string *in)
{
	const char *s = ZSTR_VAL(in);
	size_t n = ZSTR_LEN(in), i, o;
#define KEEP(c) (((c) >= 'a' && (c) <= 'z') || is_digit(c) || (c) == '_' || (c) == '-')
	for (i = 0; i < n && KEEP(s[i]); i++);
	if (i == n) return zend_string_copy(in);
	zend_string *out = zend_string_alloc(n, 0);
	memcpy(ZSTR_VAL(out), s, i);
	for (o = i; i < n; i++) {
		char c = s[i];
		if (c >= 'A' && c <= 'Z') c |= 0x20;
		if (KEEP(c)) ZSTR_VAL(out)[o++] = c;
	}
#undef KEEP
	if (o == 0) { zend_string_efree(out); return ZSTR_EMPTY_ALLOC(); }
	out = zend_string_truncate(out, o, 0);
	ZSTR_VAL(out)[o] = '\0';
	return out;
}

bool wrf_is_serialized(zend_string *in, bool strict)
{
	if (ZSTR_LEN(in) < 2) return false; /* shortest accepted form is "N;" */
	/* php_trim() so that the set of trimmed bytes always follows this PHP version. */
	zend_string *t = php_trim(in, NULL, 0, 3);
	const char *s = ZSTR_VAL(t);
	size_t n = ZSTR_LEN(t), i;
	bool r = false;

	if (n == 2 && s[0] == 'N' && s[1] == ';') { r = true; goto done; }
	if (n < 4 || s[1] != ':') goto done;
	if (strict) {
		if (s[n - 1] != ';' && s[n - 1] != '}') goto done;
	} else {
		const char *semi = memchr(s, ';', n), *brace = memchr(s, '}', n);
		if (!semi && !brace) goto done;
		if (semi && semi - s < 3) goto done;
		if (brace && brace - s < 4) goto done;
	}
	switch (s[0]) {
		case 's':
			if (strict ? s[n - 2] != '"' : !memchr(s, '"', n)) goto done;
			ZEND_FALLTHROUGH;
		case 'a': case 'O': case 'E':
			for (i = 2; i < n && is_digit(s[i]); i++);
			r = i > 2 && i < n && s[i] == ':';
			break;
		case 'b': case 'i': case 'd':
			for (i = 2; i < n && (is_digit(s[i]) || s[i] == '.' || s[i] == 'E' || s[i] == '+' || s[i] == '-'); i++);
			r = i > 2 && i < n && s[i] == ';' && (!strict || i == n - 1);
			break;
	}
done:
	zend_string_release(t);
	return r;
}

zend_string *wrf_utf8_uri_encode(zend_string *in, zend_long limit, bool ascii)
{
	static const char HEX[] = "0123456789ABCDEF", hex[] = "0123456789abcdef";
	const unsigned char *s = (const unsigned char *) ZSTR_VAL(in);
	size_t n = ZSTR_LEN(in);
	unsigned char v[4];
	int have = 0, want = 1;
	zend_long len = 0;
	smart_str out = {0};

	for (size_t i = 0; i < n; i++) {
		unsigned char c = s[i];
		if (c < 128) {
			bool plain = !ascii || is_alpha(c) || is_digit(c) || c == '-' || c == '_' || c == '.' || c == '~';
			int l = plain ? 1 : 3;
			if (limit && len + l > limit) break;
			if (plain) {
				smart_str_appendc(&out, c);
			} else {
				char b[3] = { '%', HEX[c >> 4], HEX[c & 15] };
				smart_str_appendl(&out, b, 3);
			}
			len += l;
		} else {
			if (have == 0) want = c < 224 ? 2 : c < 240 ? 3 : 4;
			v[have++] = c;
			if (limit && len + want * 3 > limit) break;
			if (have == want) {
				for (int j = 0; j < want; j++) {
					char b[3] = { '%', hex[v[j] >> 4], hex[v[j] & 15] };
					smart_str_appendl(&out, b, 3);
				}
				len += want * 3;
				have = 0; want = 1;
			}
		}
	}
	return smart_str_extract(&out);
}
