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

/* Compile the paper `tex` (from the file `name`, used in error messages) to
 * Lean, with `input` (the puzzle input) embedded for the answer. Calls
 * plat_out with the Lean source, or plat_err + plat_fail on error. */
void jean_compile(const char *name, const char *tex, int texlen, const char *input, int inlen);

#endif
