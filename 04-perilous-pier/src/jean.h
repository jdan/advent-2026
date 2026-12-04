/* Jean (Jordan's Lean): compiles a LaTeX paper to a Lean 4 file.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these functions.
 */
#ifndef JEAN_H
#define JEAN_H

/* Append text to the generated Lean file. */
void plat_out(const char *buf, int len);
/* Write a compiler error message. */
void plat_err(const char *buf, int len);
/* Abort compilation. Must not return. */
_Noreturn void plat_fail(void);
/* Read a file that the paper cites (\JeanCite{part1} reads part1.tex, next to
 * the paper). Sets *buf and returns its length, or returns -1. */
int plat_read(const char *name, int namelen, const char **buf);

/* Compile the paper `tex` (from the file `name`, used in error messages) to
 * a Lean module, with `input` (the puzzle input) embedded for the answer.
 * A `library` build leaves out the answer, for papers that are cited. Calls
 * plat_out with the Lean source, or plat_err + plat_fail on error. */
void jean_compile(const char *name, const char *tex, int texlen, const char *input, int inlen, int library);

/* The Jean prelude, the Lean module `Jean` that every paper imports. */
void jean_prelude(void);

#endif
