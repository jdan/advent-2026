/* wasm host glue. No WASI, no libc: the embedder provides
 *   env.host_out(ptr, len)   — the generated Lean
 *   env.host_err(ptr, len)   — compiler error text
 *   env.host_fail()          — throw / abort
 * and calls the exports:
 *   jean_buffer(n) -> ptr    — scratch space for the paper + input
 *   jean_main(tex, texlen, in, inlen)
 */
#include "jean.h"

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
__attribute__((export_name("jean_buffer"))) void *jean_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

static const char *paper_name = "paper.tex";
__attribute__((export_name("jean_name"))) void jean_name(const char *name) { paper_name = name; }

__attribute__((export_name("jean_main"))) void jean_main(const char *tex, int texlen, const char *in, int inlen) {
    jean_compile(paper_name, tex, texlen, in, inlen);
}
