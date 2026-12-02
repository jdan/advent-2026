/* NINELIVES — interpreter core.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these three functions.
 */
#ifndef NL_H
#define NL_H

/* Write bytes to the program's output. */
void plat_write(const char *buf, int len);
/* Hand back the full puzzle input (stdin). Called at most once. */
void plat_input(const char **buf, int *len);
/* Abort the run. Must not return. */
_Noreturn void plat_fail(void);

/* Run a program. Returns normally on success; calls plat_fail on error. */
void nl_run(const char *src, int len);

#endif
