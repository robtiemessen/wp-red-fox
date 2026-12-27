/*
 * Key/value cache in a memory-mapped file, shared by every PHP process on the machine
 * (FPM workers and the command line alike).
 *
 * Entries live in a ring: new ones are appended at the head and push out the oldest at
 * the tail, so the file never grows or fragments. One process-shared robust mutex guards
 * everything; only memory copies happen while it is held. If a process dies holding it,
 * the next one empties the cache, because the content can no longer be trusted.
 */
#ifndef _GNU_SOURCE
# define _GNU_SOURCE
#endif
#include "wrf_cache.h"
#include "ext/standard/php_var.h"
#include "zend_smart_str.h"
#include "zend_exceptions.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0x31306e7077ULL /* bump when the layout changes */
#define UNIT 64u
#define NIL UINT32_MAX

enum { T_DEAD, T_SERIALIZED, T_STRING, T_LONG };

typedef struct {
	uint64_t hash;
	uint32_t next;       /* next entry in the bucket, in units */
	uint32_t units;      /* total size */
	uint32_t klen, vlen;
	uint32_t type;
	uint32_t pad;
	int64_t expires;     /* 0 = never */
	char data[];         /* key, then value */
} entry;

typedef struct {
	uint64_t magic;
	uint64_t size;
	pthread_mutex_t lock;
	uint32_t buckets, units;       /* counts */
	uint32_t head, tail, used;     /* ring state, in units */
	uint32_t entries;
	uint64_t hits, misses, writes, evictions, resets;
} header;

static struct {
	char *path;
	size_t size;
	header *h;
	uint32_t *bucket;
	char *ring;
	char *buf;
	size_t buf_size;
	bool failed;
	HashTable *memo;     /* kind => (input => result), all persistent and immutable */
	size_t memo_size, memo_used;
} C;

static inline entry *at(uint32_t u) { return (entry *) (C.ring + (size_t) u * UNIT); }

static void reset(void)
{
	memset(C.bucket, 0xff, sizeof(uint32_t) * C.h->buckets);
	C.h->head = C.h->tail = C.h->used = C.h->entries = 0;
}

static void layout(void)
{
	/* One bucket per KiB keeps chains short for typical entries. */
	uint32_t buckets = 1024;
	while ((size_t) buckets * 1024 < C.size) buckets <<= 1;
	size_t off = (sizeof(header) + 63) & ~(size_t) 63;
	C.bucket = (uint32_t *) ((char *) C.h + off);
	off = (off + buckets * sizeof(uint32_t) + 63) & ~(size_t) 63;
	C.ring = (char *) C.h + off;
	C.h->buckets = buckets;
	C.h->units = (uint32_t) ((C.size - off) / UNIT);
}

static bool map(void)
{
	if (C.h) return true;
	if (C.failed || !C.path) return false;
	C.failed = true; /* until proven otherwise; do not retry on every call */
	int fd = open(C.path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) goto error;
	if (flock(fd, LOCK_EX)) { close(fd); goto error; }
	struct stat st;
	bool fresh = fstat(fd, &st) || (size_t) st.st_size != C.size;
	/* Another size is in use by processes with other settings: leave their file alone. */
	if (fresh && st.st_size != 0) { close(fd); errno = EBUSY; goto error; }
	/* Reserve real blocks, or a full disk would surface later as SIGBUS. */
	if (fresh) {
		int e = posix_fallocate(fd, 0, (off_t) C.size);
		if (e) { if (ftruncate(fd, 0)) { /* nothing more to do */ } close(fd); errno = e; goto error; }
	}
	void *m = mmap(NULL, C.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) { close(fd); goto error; }
	C.h = m;
	if (!fresh && (C.h->magic != MAGIC || C.h->size != C.size)) fresh = true;
	if (fresh) {
		pthread_mutexattr_t a;
		memset(C.h, 0, sizeof(header));
		C.h->size = C.size;
		pthread_mutexattr_init(&a);
		pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
		pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
		pthread_mutex_init(&C.h->lock, &a);
		pthread_mutexattr_destroy(&a);
	}
	layout();
	if (fresh) { reset(); C.h->magic = MAGIC; }
	close(fd); /* also releases the flock; the mapping stays */
	C.failed = false;
	return true;
error:
	php_error_docref(NULL, E_WARNING, "object cache %s is not available: %s", C.path, strerror(errno));
	return false;
}

static bool lock(void)
{
	if (!map()) return false;
	int e = pthread_mutex_lock(&C.h->lock);
	if (e == EOWNERDEAD) {
		reset();
		C.h->resets++;
		pthread_mutex_consistent(&C.h->lock);
		return true;
	}
	return e == 0;
}
static inline void unlock(void) { pthread_mutex_unlock(&C.h->lock); }

static uint32_t find(uint64_t hash, const char *key, size_t klen, uint32_t **link)
{
	uint32_t *p = &C.bucket[hash & (C.h->buckets - 1)];
	for (; *p != NIL; p = &at(*p)->next) {
		entry *e = at(*p);
		if (e->hash == hash && e->klen == klen && !memcmp(e->data, key, klen)) {
			if (e->expires && e->expires <= time(NULL)) break;
			if (link) *link = p;
			return *p;
		}
	}
	if (*p != NIL) { /* expired */
		entry *e = at(*p);
		*p = e->next;
		e->type = T_DEAD;
		C.h->entries--;
	}
	return NIL;
}

static void drop(uint32_t *link)
{
	entry *e = at(*link);
	*link = e->next;
	e->type = T_DEAD; /* space is reclaimed when the tail passes */
	C.h->entries--;
}

static void evict_tail(void)
{
	entry *e = at(C.h->tail);
	if (e->type != T_DEAD) {
		uint32_t *p = &C.bucket[e->hash & (C.h->buckets - 1)];
		while (*p != C.h->tail) p = &at(*p)->next;
		drop(p);
		C.h->evictions++;
	}
	C.h->used -= e->units;
	C.h->tail += e->units;
	if (C.h->tail == C.h->units) C.h->tail = 0;
}

static uint32_t reserve(uint32_t n)
{
	header *h = C.h;
	for (;;) {
		if (h->used == 0) h->head = h->tail = 0;
		if (h->used == 0 || h->head > h->tail) {
			uint32_t end = h->units - h->head;
			if (end >= n) break;
			if (end) { /* too little room before the end: skip it */
				entry *e = at(h->head);
				e->type = T_DEAD;
				e->units = end;
				h->used += end;
			}
			h->head = 0;
		} else if (h->head < h->tail && h->tail - h->head >= n) {
			break;
		} else {
			evict_tail();
		}
	}
	uint32_t u = h->head;
	at(u)->units = n;
	h->used += n;
	h->head += n;
	if (h->head == h->units) h->head = 0;
	return u;
}

/* mode: 0 always, 1 only if absent, 2 only if present */
static bool store(zend_string *key, uint32_t type, const char *val, size_t vlen, zend_long ttl, zend_long mode)
{
	uint64_t hash = zend_string_hash_val(key);
	size_t bytes = offsetof(entry, data) + ZSTR_LEN(key) + vlen;
	if (!map()) return false;
	bool fits = bytes / UNIT + 1 <= C.h->units / 8 && ZSTR_LEN(key) < UINT32_MAX / 2;
	if (!lock()) return false;
	uint32_t *link;
	bool present = find(hash, ZSTR_VAL(key), ZSTR_LEN(key), &link) != NIL;
	if ((mode == 1 && present) || (mode == 2 && !present)) { unlock(); return false; }
	if (present) drop(link); /* also when it does not fit: never leave an outdated value */
	if (fits) {
		uint32_t u = reserve((uint32_t) ((bytes + UNIT - 1) / UNIT));
		entry *e = at(u);
		e->hash = hash;
		e->klen = (uint32_t) ZSTR_LEN(key);
		e->vlen = (uint32_t) vlen;
		e->type = type;
		e->expires = ttl > 0 ? (int64_t) time(NULL) + ttl : 0;
		memcpy(e->data, ZSTR_VAL(key), ZSTR_LEN(key));
		memcpy(e->data + ZSTR_LEN(key), val, vlen);
		link = &C.bucket[hash & (C.h->buckets - 1)];
		e->next = *link;
		*link = u;
		C.h->entries++;
		C.h->writes++;
	}
	unlock();
	return fits;
}

static bool fetch(zend_string *key, zval *return_value)
{
	uint64_t hash = zend_string_hash_val(key);
	uint32_t type = T_DEAD;
	size_t len = 0;
	if (lock()) {
		uint32_t u = find(hash, ZSTR_VAL(key), ZSTR_LEN(key), NULL);
		if (u != NIL) {
			entry *e = at(u);
			len = e->vlen;
			/* malloc, not emalloc: hitting memory_limit here would leave the lock held. */
			if (len > C.buf_size) {
				char *n = realloc(C.buf, len + 4096);
				if (n) { C.buf = n; C.buf_size = len + 4096; }
			}
			if (len <= C.buf_size) {
				type = e->type;
				memcpy(C.buf, e->data + e->klen, len);
			}
		}
		if (type != T_DEAD) C.h->hits++; else C.h->misses++;
		unlock();
	}
	ZVAL_FALSE(return_value);
	if (type == T_STRING) {
		ZVAL_STRINGL(return_value, C.buf, len);
	} else if (type == T_LONG) {
		zend_long v;
		memcpy(&v, C.buf, sizeof(v));
		ZVAL_LONG(return_value, v);
	} else if (type == T_SERIALIZED) {
		/* __wakeup() and friends may use the cache themselves, so take the buffer away. */
		char *mine = C.buf;
		size_t mine_size = C.buf_size;
		C.buf = NULL; C.buf_size = 0;
		const unsigned char *p = (const unsigned char *) mine;
		php_unserialize_data_t d;
		zval tmp;
		bool ok = false;
		ZVAL_UNDEF(&tmp);
		zend_try {
			PHP_VAR_UNSERIALIZE_INIT(d);
			ok = php_var_unserialize(&tmp, &p, p + len, &d);
			if (ok) ZVAL_COPY_DEREF(return_value, &tmp);
			PHP_VAR_UNSERIALIZE_DESTROY(d);
			zval_ptr_dtor(&tmp);
		} zend_catch {
			free(mine);
			zend_bailout();
		} zend_end_try();
		if (C.buf) free(mine);
		else { C.buf = mine; C.buf_size = mine_size; }
		if (!ok) type = T_DEAD;
	}
	return type != T_DEAD;
}

PHP_FUNCTION(wp_red_fox_cache_get)
{
	zend_string *key;
	zval *found = NULL;
	ZEND_PARSE_PARAMETERS_START(1, 2)
		Z_PARAM_STR(key)
		Z_PARAM_OPTIONAL
		Z_PARAM_ZVAL(found)
	ZEND_PARSE_PARAMETERS_END();
	bool ok = fetch(key, return_value);
	if (found) ZEND_TRY_ASSIGN_REF_BOOL(found, ok);
}

PHP_FUNCTION(wp_red_fox_cache_set)
{
	zend_string *key;
	zval *value;
	zend_long ttl = 0, mode = 0;
	ZEND_PARSE_PARAMETERS_START(2, 4)
		Z_PARAM_STR(key)
		Z_PARAM_ZVAL(value)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(ttl)
		Z_PARAM_LONG(mode)
	ZEND_PARSE_PARAMETERS_END();

	if (Z_TYPE_P(value) == IS_STRING) {
		RETURN_BOOL(store(key, T_STRING, Z_STRVAL_P(value), Z_STRLEN_P(value), ttl, mode));
	}
	if (Z_TYPE_P(value) == IS_LONG) {
		RETURN_BOOL(store(key, T_LONG, (char *) &Z_LVAL_P(value), sizeof(zend_long), ttl, mode));
	}
	smart_str s = {0};
	php_serialize_data_t d;
	PHP_VAR_SERIALIZE_INIT(d);
	php_var_serialize(&s, value, &d);
	PHP_VAR_SERIALIZE_DESTROY(d);
	if (EG(exception) || !s.s) { /* closures etc. cannot be shared */
		zend_clear_exception();
		smart_str_free(&s);
		uint32_t *link;
		if (lock()) { /* the old value is outdated all the same */
			if (find(zend_string_hash_val(key), ZSTR_VAL(key), ZSTR_LEN(key), &link) != NIL) drop(link);
			unlock();
		}
		RETURN_FALSE;
	}
	RETVAL_BOOL(store(key, T_SERIALIZED, ZSTR_VAL(s.s), ZSTR_LEN(s.s), ttl, mode));
	smart_str_free(&s);
}

PHP_FUNCTION(wp_red_fox_cache_delete)
{
	zend_string *key;
	uint32_t *link;
	ZEND_PARSE_PARAMETERS_START(1, 1)
		Z_PARAM_STR(key)
	ZEND_PARSE_PARAMETERS_END();
	if (!lock()) RETURN_FALSE;
	bool there = find(zend_string_hash_val(key), ZSTR_VAL(key), ZSTR_LEN(key), &link) != NIL;
	if (there) drop(link);
	unlock();
	RETURN_BOOL(there);
}

/* Atomic. Like WordPress: never below zero, and false when the key is missing or not an integer. */
PHP_FUNCTION(wp_red_fox_cache_incr)
{
	zend_string *key;
	zend_long by, v = 0;
	bool ok = false;
	ZEND_PARSE_PARAMETERS_START(2, 2)
		Z_PARAM_STR(key)
		Z_PARAM_LONG(by)
	ZEND_PARSE_PARAMETERS_END();
	if (!lock()) RETURN_FALSE;
	uint32_t u = find(zend_string_hash_val(key), ZSTR_VAL(key), ZSTR_LEN(key), NULL);
	if (u != NIL && at(u)->type == T_LONG) {
		char *p = at(u)->data + at(u)->klen;
		memcpy(&v, p, sizeof(v));
		if (__builtin_add_overflow(v, by, &v)) v = by > 0 ? ZEND_LONG_MAX : 0;
		if (v < 0) v = 0;
		memcpy(p, &v, sizeof(v));
		ok = true;
	}
	unlock();
	if (ok) RETURN_LONG(v);
	RETURN_FALSE;
}

/* Walks the whole ring; meant for the rare flush of one group. */
PHP_FUNCTION(wp_red_fox_cache_delete_prefix)
{
	zend_string *prefix;
	ZEND_PARSE_PARAMETERS_START(1, 1)
		Z_PARAM_STR(prefix)
	ZEND_PARSE_PARAMETERS_END();
	if (!lock()) RETURN_FALSE;
	zend_long n = 0;
	for (uint32_t b = 0; b < C.h->buckets; b++) {
		for (uint32_t *p = &C.bucket[b]; *p != NIL;) {
			entry *e = at(*p);
			if (e->klen >= ZSTR_LEN(prefix) && !memcmp(e->data, ZSTR_VAL(prefix), ZSTR_LEN(prefix))) {
				drop(p);
				n++;
			} else {
				p = &e->next;
			}
		}
	}
	unlock();
	RETURN_LONG(n);
}

PHP_FUNCTION(wp_red_fox_cache_flush)
{
	ZEND_PARSE_PARAMETERS_NONE();
	if (!lock()) RETURN_FALSE;
	reset();
	unlock();
	RETURN_TRUE;
}

PHP_FUNCTION(wp_red_fox_cache_stats)
{
	ZEND_PARSE_PARAMETERS_NONE();
	if (!lock()) RETURN_FALSE;
	header h = *C.h;
	unlock();
	array_init(return_value);
	add_assoc_string(return_value, "file", C.path);
	add_assoc_long(return_value, "size", (zend_long) h.size);
	add_assoc_long(return_value, "used", (zend_long) h.used * UNIT);
	add_assoc_long(return_value, "entries", h.entries);
	add_assoc_long(return_value, "hits", (zend_long) h.hits);
	add_assoc_long(return_value, "misses", (zend_long) h.misses);
	add_assoc_long(return_value, "writes", (zend_long) h.writes);
	add_assoc_long(return_value, "evictions", (zend_long) h.evictions);
	add_assoc_long(return_value, "resets", (zend_long) h.resets);
}

/*
 * Results of pure functions, looked up by their complete input. Every worker keeps the ones it
 * has seen as immutable values, which PHP can use without copying (like constants in OPcache);
 * the shared file hands them to the other workers.
 */
static zend_string *persist_str(zend_string *s)
{
	zend_string *n = zend_string_init(ZSTR_VAL(s), ZSTR_LEN(s), 1);
	zend_string_hash_val(n);
	GC_SET_REFCOUNT(n, 1);
	GC_ADD_FLAGS(n, IS_STR_INTERNED | IS_STR_PERMANENT | (ZSTR_IS_VALID_UTF8(s) ? IS_STR_VALID_UTF8 : 0));
	C.memo_used += _ZSTR_STRUCT_SIZE(ZSTR_LEN(s));
	return n;
}

/* Only plain data: objects and references have an identity and cannot be shared. */
static bool plain(zval *v)
{
	if (Z_TYPE_P(v) == IS_ARRAY) {
		zval *e;
		if (GC_IS_RECURSIVE(Z_ARRVAL_P(v))) return false;
		ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(v), e) {
			if (!plain(e)) return false;
		} ZEND_HASH_FOREACH_END();
		return true;
	}
	return Z_TYPE_P(v) <= IS_STRING && Z_TYPE_P(v) != IS_UNDEF;
}

static void persist(zval *dst, zval *src)
{
	if (Z_TYPE_P(src) == IS_STRING) {
		ZVAL_INTERNED_STR(dst, persist_str(Z_STR_P(src)));
	} else if (Z_TYPE_P(src) == IS_ARRAY && !zend_hash_num_elements(Z_ARRVAL_P(src))) {
		ZVAL_EMPTY_ARRAY(dst);
	} else if (Z_TYPE_P(src) == IS_ARRAY) {
		HashTable *from = Z_ARRVAL_P(src), *to = pemalloc(sizeof(HashTable), 1);
		zend_ulong h;
		zend_string *k;
		zval *v, n;
		zend_hash_init(to, zend_hash_num_elements(from), NULL, NULL, 1);
		if (HT_IS_PACKED(from)) zend_hash_real_init_packed(to); else zend_hash_real_init_mixed(to);
		ZEND_HASH_FOREACH_KEY_VAL(from, h, k, v) {
			persist(&n, v);
			if (k) zend_hash_add_new(to, persist_str(k), &n);
			else zend_hash_index_add_new(to, h, &n);
		} ZEND_HASH_FOREACH_END();
		to->nNextFreeElement = from->nNextFreeElement;
		to->nInternalPointer = 0;
		C.memo_used += sizeof(HashTable) + (HT_IS_PACKED(to) ? HT_PACKED_SIZE(to) : HT_SIZE(to));
		GC_SET_REFCOUNT(to, 2);
		GC_ADD_FLAGS(to, IS_ARRAY_IMMUTABLE);
		ZVAL_ARR(dst, to);
		Z_TYPE_INFO_P(dst) = IS_ARRAY; /* not refcounted */
	} else {
		ZVAL_COPY_VALUE(dst, src);
	}
}

static void memo_free(zval *v)
{
	if (Z_TYPE_P(v) == IS_STRING) {
		free(Z_STR_P(v));
	} else if (Z_TYPE_P(v) == IS_ARRAY && Z_ARRVAL_P(v) != &zend_empty_array) {
		HashTable *ht = Z_ARRVAL_P(v);
		zend_string *k;
		zval *e;
		ZEND_HASH_FOREACH_STR_KEY_VAL(ht, k, e) {
			memo_free(e);
			if (k) free(k);
		} ZEND_HASH_FOREACH_END();
		free(HT_GET_DATA_ADDR(ht)); /* same formula for packed tables */
		free(ht);
	}
}

static void memo_clear(void)
{
	if (!C.memo) return;
	zval all;
	ZVAL_ARR(&all, C.memo);
	memo_free(&all);
	C.memo = NULL;
	C.memo_used = 0;
}

/* Values may be referenced until the very end of a request, so make room at the start of the next. */
void wrf_memo_rinit(void)
{
	if (C.memo_used > C.memo_size) memo_clear();
}

static HashTable *new_table(void)
{
	HashTable *t = pemalloc(sizeof(HashTable), 1);
	zend_hash_init(t, 64, NULL, NULL, 1);
	zend_hash_real_init_mixed(t);
	return t;
}

/* Beyond twice the limit a single long request must not keep growing either. */
static zval *memo_add(zend_string *kind, zend_string *input, zval *value)
{
	if (C.memo_used > 2 * C.memo_size || ZSTR_LEN(input) > C.memo_size / 8) return NULL;
	if (!C.memo) C.memo = new_table();
	zval *t = zend_hash_find(C.memo, kind), n;
	if (!t) {
		ZVAL_ARR(&n, new_table());
		t = zend_hash_add_new(C.memo, persist_str(kind), &n);
	}
	zval *old = zend_hash_find(Z_ARRVAL_P(t), input);
	if (old) return old;
	persist(&n, value);
	C.memo_used += sizeof(Bucket);
	return zend_hash_add_new(Z_ARRVAL_P(t), persist_str(input), &n);
}

static zend_string *memo_key(zend_string *kind, zend_string *input)
{
	return zend_string_concat3("memo", sizeof("memo"), ZSTR_VAL(kind), ZSTR_LEN(kind) + 1, ZSTR_VAL(input), ZSTR_LEN(input));
}

/* null when there is no result yet */
PHP_FUNCTION(wp_red_fox_memo_get)
{
	zend_string *kind, *input;
	ZEND_PARSE_PARAMETERS_START(2, 2)
		Z_PARAM_STR(kind)
		Z_PARAM_STR(input)
	ZEND_PARSE_PARAMETERS_END();
	if (!C.memo_size) RETURN_NULL();
	zval *t = C.memo ? zend_hash_find(C.memo, kind) : NULL;
	zval *v = t ? zend_hash_find(Z_ARRVAL_P(t), input) : NULL;
	if (v) RETURN_COPY_VALUE(v);
	if (!C.path) RETURN_NULL();
	zend_string *key = memo_key(kind, input);
	bool ok = fetch(key, return_value);
	zend_string_release(key);
	if (!ok) RETURN_NULL();
	if (plain(return_value) && (v = memo_add(kind, input, return_value))) {
		zval_ptr_dtor(return_value);
		RETURN_COPY_VALUE(v);
	}
}

PHP_FUNCTION(wp_red_fox_memo_set)
{
	zend_string *kind, *input;
	zval *value;
	ZEND_PARSE_PARAMETERS_START(3, 3)
		Z_PARAM_STR(kind)
		Z_PARAM_STR(input)
		Z_PARAM_ZVAL(value)
	ZEND_PARSE_PARAMETERS_END();
	if (!C.memo_size || Z_TYPE_P(value) == IS_NULL || !plain(value)) RETURN_FALSE;
	memo_add(kind, input, value);
	if (C.path) {
		zend_string *key = memo_key(kind, input);
		if (Z_TYPE_P(value) == IS_STRING) {
			store(key, T_STRING, Z_STRVAL_P(value), Z_STRLEN_P(value), 0, 0);
		} else {
			smart_str s = {0};
			php_serialize_data_t d;
			PHP_VAR_SERIALIZE_INIT(d);
			php_var_serialize(&s, value, &d);
			PHP_VAR_SERIALIZE_DESTROY(d);
			if (s.s) store(key, T_SERIALIZED, ZSTR_VAL(s.s), ZSTR_LEN(s.s), 0, 0);
			smart_str_free(&s);
		}
		zend_string_release(key);
	}
	RETURN_TRUE;
}

void wrf_cache_config(const char *path, zend_long size, zend_long memo_size)
{
	C.memo_size = memo_size > 0 ? (size_t) memo_size : 0;
	if (!path || !*path || size < 1024 * 1024 || (uint64_t) size > (uint64_t) UINT32_MAX * UNIT) return;
	C.path = strdup(path);
	C.size = (size_t) size & ~(size_t) 65535;
}

void wrf_cache_shutdown(void)
{
	memo_clear();
	if (C.h) munmap(C.h, C.size);
	free(C.path);
	free(C.buf);
	memset(&C, 0, sizeof(C));
}
