/* Jratch: the interpreter core is freestanding C. It talks to the world
 * only through these. */
#ifndef JRATCH_H
#define JRATCH_H

void plat_write(const char *buf, int len);
/* The whole of the program's input (what `ask and wait` reads). */
void plat_input(const char **buf, int *len);
_Noreturn void plat_fail(void);

/* Run a program. */
void jratch_run(const char *name, const char *src, int len);
/* Write the program's blocks as JSON, for the editor. */
void jratch_json(const char *name, const char *src, int len);
/* Write the list of blocks the language has, as JSON, for the editor. */
void jratch_specs(void);
/* Stepping, for the editor: start, then step(n) runs n blocks and returns
 * the next block's sid (its place among the file's statements), or -1. */
void jratch_start(const char *name, const char *src, int len);
int jratch_step(int n);
int jratch_current(void);
void jratch_state(void);

#endif
