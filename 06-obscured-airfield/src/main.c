/* Native host: Jalltalk program file as argv[1], puzzle input on stdin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jalltalk.h"

void plat_write(const char *buf, int len) { fwrite(buf, 1, len, stdout); }
_Noreturn void plat_fail(void) { fflush(stdout); exit(1); }

static char *slurp(FILE *f, int *len) {
    size_t cap = 1 << 16, n = 0; char *b = malloc(cap);
    for (size_t r; (r = fread(b + n, 1, cap - n, f)) > 0;)
        if ((n += r) == cap) b = realloc(b, cap *= 2);
    *len = (int)n; return b;
}

void plat_input(const char **buf, int *len) { *buf = slurp(stdin, len); }

int plat_read(const char *path, int pathlen, const char **buf) {
    char p[4096];
    if (pathlen >= (int)sizeof p) return -1;
    memcpy(p, path, (size_t)pathlen); p[pathlen] = 0;
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    int len; *buf = slurp(f, &len); fclose(f);
    return len;
}

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s program.jal < input.txt\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    int len; char *src = slurp(f, &len); fclose(f);
    jalltalk_run(argv[1], src, len);
    return 0;
}
