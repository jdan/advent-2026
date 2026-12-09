/* wasm host glue. No WASI, no libc: the embedder provides two imports
 *   env.host_write(ptr, len)   append bytes to the output
 *   env.host_fail()            throw (an error message was just written)
 * and calls the exports:
 *   jot_buffer(n) -> ptr      scratch space for the name, program and input
 *   jot_main(name, src, srclen, in, inlen)
 *   jot_short(name, src, srclen)       the program in glyphs (--terse)
 */
#include "jot.h"

__attribute__((import_module("env"), import_name("host_write"))) void host_write(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);

void plat_write(const char *buf, int len) { host_write(buf, len); }
_Noreturn void plat_fail(void) { host_fail(); }

static const char *in_buf; static int in_len;
void plat_input(const char **buf, int *len) { *buf = in_buf; *len = in_len; }

/* clang may lower loops into these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, unsigned long n) {
    unsigned char *p = d; const unsigned char *q = s;
    if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

static unsigned char scratch[16u << 20];
__attribute__((export_name("jot_buffer"))) void *jot_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("jot_main")))
void jot_main(const char *name, const char *src, int srclen, const char *in, int inlen) {
    in_buf = in; in_len = inlen;
    jot_run(name, src, srclen);
}
__attribute__((export_name("jot_short")))
void jot_short(const char *name, const char *src, int srclen) { jot_terse(name, src, srclen); }
