/* Native host:  jeanc paper.tex [-o out.lean] < input.txt
 * Writes the Lean translation of the paper, with the puzzle input (stdin)
 * embedded for the answer. Without -o, the Lean goes to stdout. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jean.h"

static const char *out_path;

void plat_out(const char *buf, int len) {
    FILE *f = out_path ? fopen(out_path, "wb") : stdout;
    if (!f) { perror(out_path); exit(1); }
    fwrite(buf, 1, len, f);
    if (out_path) fclose(f);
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
    const char *tex_path = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
        else if (!tex_path) tex_path = argv[i];
        else tex_path = 0, i = argc;
    }
    if (!tex_path) { fprintf(stderr, "usage: %s paper.tex [-o out.lean] < input.txt\n", argv[0]); return 2; }
    FILE *f = fopen(tex_path, "rb");
    if (!f) { perror(tex_path); return 2; }
    int tlen, ilen; char *tex = slurp(f, &tlen); fclose(f);
    char *in = slurp(stdin, &ilen);
    jean_compile(tex_path, tex, tlen, in, ilen);
    return 0;
}
