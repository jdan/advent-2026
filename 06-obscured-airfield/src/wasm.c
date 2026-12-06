/* wasm host glue. No WASI, no libc: the embedder provides two imports
 *   env.host_write(ptr, len)   — append bytes to output
 *   env.host_fail()            — throw / abort
 *   env.host_read(path, pathlen, dst, cap) -> len, or -1
 *                              — an imported file, copied into dst
 * and calls the exports:
 *   jalltalk_buffer(n) -> ptr    — scratch space for source + input + name
 *   jalltalk_main(name, src, srclen, in, inlen)
 */
#include "jalltalk.h"

__attribute__((import_module("env"), import_name("host_write"))) void host_write(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);
__attribute__((import_module("env"), import_name("host_read"))) int host_read(const char *, int, char *, int);

void plat_write(const char *buf, int len) { host_write(buf, len); }
_Noreturn void plat_fail(void) { host_fail(); }

static const char *in_buf; static int in_len;

static char imported[4u << 20];
static int imported_used;
int plat_read(const char *path, int pathlen, const char **buf) {
    int n = host_read(path, pathlen, imported + imported_used, (int)sizeof imported - imported_used);
    if (n < 0) return -1;
    *buf = imported + imported_used;
    imported_used += n;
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
__attribute__((export_name("jalltalk_buffer"))) void *jalltalk_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("jalltalk_main")))
void jalltalk_main(const char *name, const char *src, int srclen, const char *in, int inlen) {
    in_buf = in; in_len = inlen;
    jalltalk_run(name, src, srclen);
}
