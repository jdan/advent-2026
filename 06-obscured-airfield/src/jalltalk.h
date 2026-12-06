/* Jalltalk (Jordan's Smalltalk): everything is an object, every operation is
 * a message, and the syntax is Standard ML's.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these three functions.
 */
#ifndef JALLTALK_H
#define JALLTALK_H

/* Write bytes to the program's output. */
void plat_write(const char *buf, int len);
/* Hand back the full puzzle input (stdin). Called at most once. */
void plat_input(const char **buf, int *len);
/* Read the file at `path` (for import): set *buf and answer its length, or
 * answer -1 if it can't be read. */
int plat_read(const char *path, int pathlen, const char **buf);
/* Abort the run. Must not return. */
_Noreturn void plat_fail(void);

/* Run a program from the file `name` (used in error messages). Returns
 * normally on success; calls plat_fail on error. */
void jalltalk_run(const char *name, const char *src, int len);

#endif
