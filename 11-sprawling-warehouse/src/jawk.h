/* Jawk (Jordan's Awk): awk's records, fields and rules, in Factor's syntax.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these three functions.
 */
#ifndef JAWK_H
#define JAWK_H

/* Write bytes to the program's output. */
void plat_write(const char *buf, int len);
/* Hand back all of the input. Called at most once, and only if the program has
 * a rule that needs it. */
void plat_input(const char **buf, int *len);
/* Abort the run. Must not return. */
_Noreturn void plat_fail(void);

/* Run a program. `sets` holds the command line's -v settings, one name=value
 * per line. Returns normally on success; calls plat_fail on error. */
void jawk_run(const char *name, const char *src, int len, const char *sets, int setslen);

#endif
