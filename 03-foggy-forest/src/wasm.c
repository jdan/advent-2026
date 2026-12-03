/* wasm host glue. No WASI, no libc: the embedder provides
 *   env.host_rom(ptr, len)   — the finished cartridge
 *   env.host_err(ptr, len)   — compiler error text
 *   env.host_fail()          — throw / abort
 * and calls the exports:
 *   ts_buffer(n) -> ptr      — scratch space for source + input
 *   ts_main(src, srclen, in, inlen)
 */
#include "ts.h"

__attribute__((import_module("env"), import_name("host_rom"))) void host_rom(const char *, int);
__attribute__((import_module("env"), import_name("host_err"))) void host_err(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);

void plat_rom(const char *buf, int len) { host_rom(buf, len); }
void plat_err(const char *buf, int len) { host_err(buf, len); }
_Noreturn void plat_fail(void) { host_fail(); }

/* clang may lower loops into these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, unsigned long n) {
    unsigned char *p = d; const unsigned char *q = s;
    if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}
int memcmp(const void *a, const void *b, unsigned long n) {
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}

static unsigned char scratch[8u << 20];
__attribute__((export_name("ts_buffer"))) void *ts_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("ts_define"))) void ts_define_export(const char *name, int len, int value) { ts_define(name, len, value); }

__attribute__((export_name("ts_main"))) void ts_main(const char *src, int srclen, const char *in, int inlen) {
    ts_compile("program.tree", src, srclen, in, inlen);
}
