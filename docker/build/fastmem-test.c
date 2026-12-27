/* Compares fastmem.c with plain loops, right up against unmapped pages. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
static int sgn(int v) { return (v > 0) - (v < 0); }
int main(void)
{
	long pg = sysconf(_SC_PAGESIZE);
	unsigned char *m[2];
	for (int i = 0; i < 2; i++) {
		m[i] = mmap(0, 3 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		mprotect(m[i] + pg, pg, PROT_READ | PROT_WRITE);
	}
	int (*volatile cmp)(const void *, const void *, size_t) = memcmp;
	void *(*volatile chr)(const void *, int, size_t) = memchr;
	for (long it = 0; it < 6000000; it++) {
		size_t n = rand() % (it & 7 ? 40 : 300), oa = it & 1 ? pg - n : (size_t) rand() % 40, ob = it & 2 ? pg - n : (size_t) rand() % 40;
		unsigned char *a = m[0] + pg + oa, *b = m[1] + pg + ob;
		for (size_t i = 0; i < n; i++) b[i] = a[i] = rand() % 3 * 127;
		if (n && it % 3) b[rand() % n] = rand();
		int want = 0;
		for (size_t i = 0; i < n; i++) if (a[i] != b[i]) { want = a[i] - b[i]; break; }
		if (sgn(cmp(a, b, n)) != sgn(want)) { printf("memcmp n=%zu\n", n); return 1; }
		int c = rand() % 4 * 127; void *w = NULL;
		for (size_t i = 0; i < n; i++) if (a[i] == (unsigned char) c) { w = a + i; break; }
		if (chr(a, c, n) != w) { printf("memchr n=%zu\n", n); return 1; }
	}
	puts("fastmem ok");
	return 0;
}
