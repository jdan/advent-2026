/* Native host: jawk program.jawk [input files], or the input on stdin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jawk.h"

static char **files; static int nfiles;

void plat_write(const char *buf, int len) { fwrite(buf, 1, (size_t)len, stdout); }
_Noreturn void plat_fail(void) { fflush(stdout); exit(1); }

typedef struct { char *b; size_t n, cap; } Bytes;
static void slurp(FILE *f, Bytes *t) {
    for (size_t r;;) {
        if (t->cap - t->n < 1 << 16) t->b = realloc(t->b, t->cap = t->cap * 2 + (1 << 17));
        if (!(r = fread(t->b + t->n, 1, t->cap - t->n, f))) return;
        t->n += r;
    }
}
static void slurp_path(const char *path, Bytes *t) {
    FILE *f = fopen(path, "rb");
    if (!f) { fflush(stdout); perror(path); exit(2); }
    slurp(f, t); fclose(f);
}

void plat_input(const char **buf, int *len) {
    Bytes t = { 0 };
    if (!nfiles) slurp(stdin, &t);
    for (int i = 0; i < nfiles; i++) slurp_path(files[i], &t);
    *buf = t.b; *len = (int)t.n;
}

static int usage(const char *me) {
    fprintf(stderr, "usage: %s [-F separator] [-v name=value] program.jawk [input...]\n"
                    "       %s [-F separator] [-v name=value] -e 'program' [input...]\n", me, me);
    return 2;
}
static void setting(Bytes *t, const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    t->b = realloc(t->b, t->n + n + m + 1);
    memcpy(t->b + t->n, a, n); memcpy(t->b + t->n + n, b, m); t->n += n + m; t->b[t->n++] = '\n';
}

int main(int argc, char **argv) {
    Bytes src = { 0 }, sets = { 0 }; const char *name = "-e"; int i = 1, inline_src = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        char o = argv[i][1];
        if (!strchr("Fve", o)) return usage(argv[0]);
        const char *v = argv[i][2] ? argv[i] + 2 : ++i < argc ? argv[i] : 0;
        if (!v) return usage(argv[0]);
        if (o == 'F') setting(&sets, "FS=", v);
        else if (o == 'v') setting(&sets, "", v);
        else { src.b = (char *)v; src.n = strlen(v); inline_src = 1; }
    }
    if (!inline_src) {
        if (i == argc) return usage(argv[0]);
        slurp_path(name = argv[i++], &src);
    }
    files = argv + i; nfiles = argc - i;
    jawk_run(name, src.b, (int)src.n, sets.b, (int)sets.n);
    return 0;
}
