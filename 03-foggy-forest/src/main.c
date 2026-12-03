/* Native host:  treesc program.tree [-o out.gba] [-D name=value ...] < input.txt
 * The puzzle input on stdin is embedded in the cartridge. -D sets a
 * compile-time option, read in the program with option("name"). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ts.h"

static FILE *out;
static const char *out_path;

void plat_rom(const char *buf, int len) {
    out = fopen(out_path, "wb");
    if (!out) { perror(out_path); exit(1); }
    fwrite(buf, 1, len, out);
    fclose(out);
}
void plat_err(const char *buf, int len) { fwrite(buf, 1, len, stderr); }
_Noreturn void plat_fail(void) { exit(1); }

static char *slurp(FILE *f, int *len) {
    size_t cap = 1 << 16, n = 0; char *b = malloc(cap);
    for (size_t r; (r = fread(b + n, 1, cap - n, f)) > 0;)
        if ((n += r) == cap) b = realloc(b, cap *= 2);
    *len = (int)n; return b;
}

int main(int argc, char **argv) {
    const char *src_path = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
        else if (!strncmp(argv[i], "-D", 2)) {
            const char *d = argv[i][2] ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : "");
            const char *eq = strchr(d, '=');
            ts_define(d, eq ? (int)(eq - d) : (int)strlen(d), eq ? atoi(eq + 1) : 1);
        }
        else if (!src_path) src_path = argv[i];
        else src_path = 0, i = argc;
    }
    if (!src_path) { fprintf(stderr, "usage: %s program.tree [-o out.gba] [-D name=value] < input.txt\n", argv[0]); return 2; }
    if (!out_path) {  /* program.tree -> program.gba */
        size_t n = strlen(src_path); char *p = malloc(n + 5);
        memcpy(p, src_path, n + 1);
        char *dot = strrchr(p, '.'), *slash = strrchr(p, '/');
        if (dot && (!slash || dot > slash)) *dot = 0;
        strcat(p, ".gba"); out_path = p;
    }
    FILE *f = fopen(src_path, "rb");
    if (!f) { perror(src_path); return 2; }
    int slen, ilen; char *src = slurp(f, &slen); fclose(f);
    char *in = slurp(stdin, &ilen);
    ts_compile(src_path, src, slen, in, ilen);
    return 0;
}
