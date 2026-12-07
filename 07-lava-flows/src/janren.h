/* miniJanren (Jordan's miniKanren): logic programming in TI-BASIC.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these three functions.
 */
#ifndef JANREN_H
#define JANREN_H

/* Write bytes to the program's output. */
void plat_write(const char *buf, int len);
/* Hand back the full puzzle input (stdin). Called at most once. */
void plat_input(const char **buf, int *len);
/* Read the file at `path` (for prgmNAME): set *buf and answer its length,
 * or answer -1 if it can't be read. */
int plat_read(const char *path, int pathlen, const char **buf);
/* Abort the run. Must not return. */
_Noreturn void plat_fail(void);

/* Run a program from the file `name` (used in error messages). Returns
 * normally on success; calls plat_fail on error. */
void janren_run(const char *name, const char *src, int len);

#endif
