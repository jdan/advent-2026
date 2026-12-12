/* Native host: juac program.luaj > program.core */
#include <stdio.h>
#include <stdlib.h>
#include "luaj.h"

void plat_out(const char *buf, int len) { fwrite(buf, 1, (size_t)len, stdout); }
void plat_err(const char *buf, int len) { fflush(stdout); fwrite(buf, 1, (size_t)len, stderr); }
_Noreturn void plat_fail(void) { fflush(stdout); exit(1); }

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s program.luaj > program.core\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    size_t cap = 1 << 16, n = 0; char *b = malloc(cap);
    for (size_t r; (r = fread(b + n, 1, cap - n, f)) > 0;) if ((n += r) == cap) b = realloc(b, cap *= 2);
    fclose(f);
    luaj_compile(argv[1], b, (int)n);
    return 0;
}
