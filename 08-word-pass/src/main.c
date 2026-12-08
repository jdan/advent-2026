/* Native host: the Jratch program as argv[1], its input on stdin.
 *   jratch prog.jr < input     run it
 *   jratch --json prog.jr      its blocks, as JSON (what the editor reads)
 *   jratch --specs             the blocks the language has, as JSON */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jratch.h"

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
    if (argc == 2 && !strcmp(argv[1], "--specs")) { jratch_specs(); return 0; }
    int json = argc == 3 && !strcmp(argv[1], "--json");
    if (argc != 2 && !json) { fprintf(stderr, "usage: %s program.jr < input.txt\n       %s --json program.jr\n       %s --specs\n", argv[0], argv[0], argv[0]); return 2; }
    const char *path = argv[argc - 1];
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    int len; char *src = slurp(f, &len); fclose(f);
    if (json) jratch_json(path, src, len); else jratch_run(path, src, len);
    return 0;
}
