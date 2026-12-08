/* wasm host glue. No WASI, no libc: the embedder provides two imports
 *   env.host_write(ptr, len)   append bytes to the output
 *   env.host_fail()            throw (an error message was just written)
 * and calls the exports:
 *   jratch_buffer(n) -> ptr    scratch space for the name, program and input
 *   jratch_main(name, src, srclen, in, inlen)
 *   jratch_parse(name, src, srclen)   the program's blocks, as JSON
 *   jratch_blocks()                   the language's blocks, as JSON
 *   jratch_begin(name, src, srclen, in, inlen), then jratch_next(n) -> sid,
 *   jratch_now() and jratch_vars(): stepping through a program
 */
#include "jratch.h"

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
__attribute__((export_name("jratch_buffer"))) void *jratch_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("jratch_main")))
void jratch_main(const char *name, const char *src, int srclen, const char *in, int inlen) {
    in_buf = in; in_len = inlen;
    jratch_run(name, src, srclen);
}
__attribute__((export_name("jratch_parse")))
void jratch_parse(const char *name, const char *src, int srclen) { jratch_json(name, src, srclen); }
__attribute__((export_name("jratch_blocks")))
void jratch_blocks(void) { jratch_specs(); }

__attribute__((export_name("jratch_begin")))
void jratch_begin(const char *name, const char *src, int srclen, const char *in, int inlen) {
    in_buf = in; in_len = inlen;
    jratch_start(name, src, srclen);
}
__attribute__((export_name("jratch_next"))) int jratch_next(int n) { return jratch_step(n); }
__attribute__((export_name("jratch_now"))) int jratch_now(void) { return jratch_current(); }
__attribute__((export_name("jratch_vars"))) void jratch_vars(void) { jratch_state(); }
