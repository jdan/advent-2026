/* wasm host glue. No WASI, no libc: the embedder provides three imports
 *   env.host_write(ptr, len)       — append bytes to output
 *   env.host_fail()                — throw / abort
 *   env.host_input(dst, cap) -> n  — copy the input into dst
 * and calls the exports:
 *   jawk_buffer(n) -> ptr          — scratch space for name + source + settings
 *   jawk_main(name, src, srclen, sets, setslen)
 */
#include "jawk.h"

__attribute__((import_module("env"), import_name("host_write"))) void host_write(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);
__attribute__((import_module("env"), import_name("host_input"))) int host_input(char *, int);

void plat_write(const char *buf, int len) { host_write(buf, len); }
_Noreturn void plat_fail(void) { host_fail(); }

static char input[64u << 20];
void plat_input(const char **buf, int *len) { *buf = input; *len = host_input(input, (int)sizeof input); }

/* clang may lower loops into these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, unsigned long n) {
    unsigned char *p = d; const unsigned char *q = s;
    if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

static unsigned char scratch[8u << 20];
__attribute__((export_name("jawk_buffer"))) void *jawk_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("jawk_main")))
void jawk_main(const char *name, const char *src, int srclen, const char *sets, int setslen) { jawk_run(name, src, srclen, sets, setslen); }
