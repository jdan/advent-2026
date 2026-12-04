/* Native host:
 *   jeanc paper.tex [-o out.lean] < input.txt   the paper's Lean module, with the
 *                                               puzzle input embedded for the answer
 *   jeanc --library paper.tex [-o out.lean]     the same without the answer, for
 *                                               a paper that another one cites
 *   jeanc --prelude [-o Jean.lean]              the Jean prelude module
 * Without -o, the Lean goes to stdout. Cited papers are read from the paper's
 * directory. */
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

static char *slurp(FILE *f, int *len);
static const char *tex_dir = "";   /* the paper's directory, for cited papers */

int plat_read(const char *name, int namelen, const char **buf) {
    char path[4096];
    snprintf(path, sizeof path, "%s%.*s", tex_dir, namelen, name);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int len; *buf = slurp(f, &len); fclose(f);
    return len;
}

static char *slurp(FILE *f, int *len) {
    size_t cap = 1 << 16, n = 0; char *b = malloc(cap);
    for (size_t r; (r = fread(b + n, 1, cap - n, f)) > 0;)
        if ((n += r) == cap) b = realloc(b, cap *= 2);
    *len = (int)n; return b;
}

int main(int argc, char **argv) {
    const char *tex_path = 0;
    int library = 0, prelude = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp(argv[i], "--library")) library = 1;
        else if (!strcmp(argv[i], "--prelude")) prelude = 1;
        else if (!tex_path) tex_path = argv[i];
        else tex_path = 0, i = argc;
    }
    if (prelude) { jean_prelude(); return 0; }
    if (!tex_path) {
        fprintf(stderr, "usage: %s [--library] paper.tex [-o out.lean] < input.txt\n       %s --prelude [-o Jean.lean]\n", argv[0], argv[0]);
        return 2;
    }
    const char *slash = strrchr(tex_path, '/');
    if (slash) {
        size_t n = (size_t)(slash - tex_path) + 1; char *d = malloc(n + 1);
        memcpy(d, tex_path, n); d[n] = 0; tex_dir = d;
    }
    FILE *f = fopen(tex_path, "rb");
    if (!f) { perror(tex_path); return 2; }
    int tlen, ilen; char *tex = slurp(f, &tlen); fclose(f);
    char *in = library ? "" : slurp(stdin, &ilen);
    if (library) ilen = 0;
    jean_compile(tex_path, tex, tlen, in, ilen, library);
    return 0;
}
