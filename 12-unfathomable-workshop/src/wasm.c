/* wasm host glue. No WASI, no libc: the embedder provides three imports
 *   env.host_out(ptr, len)   — append to the compiled Core Erlang
 *   env.host_err(ptr, len)   — append to the error message
 *   env.host_fail()          — throw / abort
 * and calls the exports:
 *   luaj_buffer(n) -> ptr    — scratch space for name + source
 *   luaj_main(name, src, srclen)
 */
#include "luaj.h"

__attribute__((import_module("env"), import_name("host_out"))) void host_out(const char *, int);
__attribute__((import_module("env"), import_name("host_err"))) void host_err(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);

void plat_out(const char *buf, int len) { host_out(buf, len); }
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

static unsigned char scratch[8u << 20];
__attribute__((export_name("luaj_buffer"))) void *luaj_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("luaj_main")))
void luaj_main(const char *name, const char *src, int srclen) { luaj_compile(name, src, srclen); }
