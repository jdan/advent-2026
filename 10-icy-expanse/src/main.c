/* Native host: JOOP program file as an argument, puzzle input on stdin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "joop.h"

void plat_write(const char *buf, int len) { fwrite(buf, 1, (size_t)len, stdout); }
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

static int usage(const char *me) {
    fprintf(stderr, "usage: %s program.joop < input.txt\n"
                    "       %s --diagram program.joop            draw its classes in the terminal\n"
                    "       %s --diagram=svg program.joop > classes.svg\n", me, me, me);
    return 2;
}

int main(int argc, char **argv) {
    int mode = JOOP_RUN; const char *path = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--diagram") || !strcmp(argv[i], "--diagram=text")) mode = JOOP_DIAGRAM_TEXT;
        else if (!strcmp(argv[i], "--diagram=svg")) mode = JOOP_DIAGRAM_SVG;
        else if (argv[i][0] == '-' || path) return usage(argv[0]);
        else path = argv[i];
    }
    if (!path) return usage(argv[0]);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    int len; char *src = slurp(f, &len); fclose(f);
    joop_main(path, src, len, mode);
    return 0;
}
