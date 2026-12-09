/* Native host:
 *   jot prog.jot < input      run it
 *   jot --terse prog.jot      the program in glyphs, as briefly as it goes */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jot.h"

void plat_write(const char *buf, int len) { fwrite(buf, 1, len, stdout); }
_Noreturn void plat_fail(void) { fflush(stdout); exit(1); }

static char *slurp(FILE *f, int *len) {
    size_t cap = 1 << 16, n = 0; char *b = malloc(cap);
    for (size_t r; (r = fread(b + n, 1, cap - n, f)) > 0;)
        if ((n += r) == cap) b = realloc(b, cap *= 2);
    *len = (int)n; return b;
}

void plat_input(const char **buf, int *len) { *buf = slurp(stdin, len); }

int main(int argc, char **argv) {
    int terse = argc == 3 && !strcmp(argv[1], "--terse");
    if (argc != 2 && !terse) { fprintf(stderr, "usage: %s program.jot < input.txt\n       %s --terse program.jot\n", argv[0], argv[0]); return 2; }
    const char *path = argv[argc - 1];
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    int len; char *src = slurp(f, &len); fclose(f);
    if (terse) jot_terse(path, src, len); else jot_run(path, src, len);
    return 0;
}
