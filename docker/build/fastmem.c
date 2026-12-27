/* musl's memcmp() works byte by byte and its memchr() word by word. PHP leans on both
 * (hash lookups, string comparison, strpos), so php gets vector versions linked in. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__aarch64__)
# include <arm_neon.h>
#elif defined(__x86_64__)
# include <emmintrin.h>
#endif

static inline uint64_t load64(const unsigned char *p) { uint64_t v; __builtin_memcpy(&v, p, 8); return v; }
static inline uint32_t load32(const unsigned char *p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
static inline int order(uint64_t a, uint64_t b)
{
	a = __builtin_bswap64(a); b = __builtin_bswap64(b);
	return (a > b) - (a < b);
}

int memcmp(const void *x, const void *y, size_t n)
{
	const unsigned char *a = x, *b = y;
	if (n >= 8) {
		const unsigned char *a_last = a + n - 8, *b_last = b + n - 8;
		while (a < a_last) {
			uint64_t p = load64(a), q = load64(b);
			if (p != q) return order(p, q);
			a += 8; b += 8;
		}
		uint64_t p = load64(a_last), q = load64(b_last);
		return p == q ? 0 : order(p, q);
	}
	if (n >= 4) {
		uint64_t p = load32(a) | (uint64_t) load32(a + n - 4) << 32, q = load32(b) | (uint64_t) load32(b + n - 4) << 32;
		return p == q ? 0 : order(p, q);
	}
	for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
	return 0;
}

/* Reads whole aligned 16-byte blocks, which can never cross into an unmapped page. */
void *memchr(const void *s, int c, size_t n)
{
	if (!n) return NULL;
	const unsigned char *p = s, *end = p + n;
	if (end < p) end = (const unsigned char *) UINTPTR_MAX;
	const unsigned char *block = (const unsigned char *) ((uintptr_t) p & ~(uintptr_t) 15);
	unsigned skip = (unsigned) (p - block);
#if defined(__aarch64__)
	const uint8x16_t want = vdupq_n_u8((unsigned char) c);
	for (;; block += 16, skip = 0) {
		uint8x16_t eq = vceqq_u8(vld1q_u8(block), want);
		uint64_t m = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)), 0);
		m = m >> (skip * 4) << (skip * 4);
		if (m) {
			const unsigned char *r = block + (__builtin_ctzll(m) >> 2);
			return r < end ? (void *) r : NULL;
		}
		if ((size_t) (end - block) <= 16) return NULL;
	}
#elif defined(__x86_64__)
	const __m128i want = _mm_set1_epi8((char) c);
	for (;; block += 16, skip = 0) {
		unsigned m = (unsigned) _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_load_si128((const __m128i *) block), want));
		m = m >> skip << skip;
		if (m) {
			const unsigned char *r = block + __builtin_ctz(m);
			return r < end ? (void *) r : NULL;
		}
		if ((size_t) (end - block) <= 16) return NULL;
	}
#else
	for (; p < end; p++) if (*p == (unsigned char) c) return (void *) p;
	return NULL;
#endif
}
