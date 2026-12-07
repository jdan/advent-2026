/* wasm host glue. No WASI, no libc: the embedder provides two imports
 *   env.host_write(ptr, len)   — append bytes to output
 *   env.host_fail()            — throw / abort
 *   env.host_read(path, pathlen, dst, cap) -> len, or -1
 *                              — a program run with prgmNAME, copied into dst
 * and calls the exports:
 *   janren_buffer(n) -> ptr    — scratch space for source + input + name
 *   janren_main(name, src, srclen, in, inlen)
 */
#include "janren.h"

__attribute__((import_module("env"), import_name("host_write"))) void host_write(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);
__attribute__((import_module("env"), import_name("host_read"))) int host_read(const char *, int, char *, int);

void plat_write(const char *buf, int len) { host_write(buf, len); }
_Noreturn void plat_fail(void) { host_fail(); }

static const char *in_buf; static int in_len;

static char programs[4u << 20];
static int programs_used;
int plat_read(const char *path, int pathlen, const char **buf) {
    int n = host_read(path, pathlen, programs + programs_used, (int)sizeof programs - programs_used);
    if (n < 0) return -1;
    *buf = programs + programs_used;
    programs_used += n;
    return n;
}
void plat_input(const char **buf, int *len) { *buf = in_buf; *len = in_len; }

/* clang may lower loops into these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, unsigned long n) {
    unsigned char *p = d; const unsigned char *q = s;
    if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

static unsigned char scratch[8u << 20];
__attribute__((export_name("janren_buffer"))) void *janren_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("janren_main")))
void janren_main(const char *name, const char *src, int srclen, const char *in, int inlen) {
    in_buf = in; in_len = inlen;
    janren_run(name, src, srclen);
}
