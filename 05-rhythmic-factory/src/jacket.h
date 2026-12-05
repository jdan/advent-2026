/* Jacket (Jordan's Racket): a Lisp with unhygienic macros and reader macros.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these three functions.
 */
#ifndef JACKET_H
#define JACKET_H

/* Write bytes to the program's output. */
void plat_write(const char *buf, int len);
/* Hand back the full puzzle input (stdin). Called at most once. */
void plat_input(const char **buf, int *len);
/* Abort the run. Must not return. */
_Noreturn void plat_fail(void);

/* Run a program from the file `name` (used in error messages). Returns
 * normally on success; calls plat_fail on error. */
void jacket_run(const char *name, const char *src, int len);

#endif
