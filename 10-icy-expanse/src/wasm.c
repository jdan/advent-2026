/* wasm host glue. No WASI, no libc: the embedder provides three imports
 *   env.host_write(ptr, len)   — append bytes to output
 *   env.host_fail()            — throw / abort
 *   env.host_read(path, pathlen, dst, cap) -> len, or -1
 *                              — a required file, copied into dst. An empty
 *                                path means the puzzle input.
 * and calls the exports:
 *   joop_buffer(n) -> ptr      — scratch space for name + source
 *   joop_run(name, src, srclen, mode)
 */
#include "joop.h"

__attribute__((import_module("env"), import_name("host_write"))) void host_write(const char *, int);
__attribute__((import_module("env"), import_name("host_fail"))) _Noreturn void host_fail(void);
__attribute__((import_module("env"), import_name("host_read"))) int host_read(const char *, int, char *, int);

void plat_write(const char *buf, int len) { host_write(buf, len); }
_Noreturn void plat_fail(void) { host_fail(); }

static char files[32u << 20];
static int files_used;
int plat_read(const char *path, int pathlen, const char **buf) {
    int n = host_read(path, pathlen, files + files_used, (int)sizeof files - files_used);
    if (n < 0) return -1;
    *buf = files + files_used;
    files_used += n;
    return n;
}
void plat_input(const char **buf, int *len) { *len = plat_read("", 0, buf); if (*len < 0) *len = 0; }

/* clang may lower loops into these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, unsigned long n) {
    unsigned char *p = d; const unsigned char *q = s;
    if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

static unsigned char scratch[8u << 20];
__attribute__((export_name("joop_buffer"))) void *joop_buffer(int n) { return n <= (int)sizeof scratch ? scratch : 0; }

__attribute__((export_name("joop_run")))
void joop_run(const char *name, const char *src, int srclen, int mode) { joop_main(name, src, srclen, mode); }
