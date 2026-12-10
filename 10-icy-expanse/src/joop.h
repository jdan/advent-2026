/* JOOP (Jordan's OOP): Ruby's syntax with the rest of the object-oriented
 * canon: abstract classes, interfaces, final, typed signatures, and class
 * diagrams.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these four functions.
 */
#ifndef JOOP_H
#define JOOP_H

/* Write bytes to the program's output. */
void plat_write(const char *buf, int len);
/* Hand back the full puzzle input (stdin). Called at most once, and only if
 * the program asks for it. */
void plat_input(const char **buf, int *len);
/* Read the file at `path` (for require_relative): set *buf and answer its
 * length, or answer -1 if it can't be read. */
int plat_read(const char *path, int pathlen, const char **buf);
/* Abort the run. Must not return. */
_Noreturn void plat_fail(void);

enum { JOOP_RUN, JOOP_DIAGRAM_TEXT, JOOP_DIAGRAM_SVG };

/* Run the program in the file `name`, or draw its class diagram instead.
 * Returns normally on success; calls plat_fail on error. */
void joop_main(const char *name, const char *src, int len, int mode);

#endif
