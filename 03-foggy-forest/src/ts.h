/* TreeScript — compiler core.
 *
 * The core is freestanding: no libc. Each host (native CLI, wasm) supplies
 * these functions.
 */
#ifndef TS_H
#define TS_H

/* Append bytes to the output cartridge (.gba). */
void plat_rom(const char *buf, int len);
/* Write a compiler error message. */
void plat_err(const char *buf, int len);
/* Abort compilation. Must not return. */
_Noreturn void plat_fail(void);

/* Define a compile-time option: option("name") in the program evaluates to
 * `value`. Options that aren't defined are 0. Call before ts_compile. */
void ts_define(const char *name, int len, int value);

/* Compile `src` (from the file `name`, used in error messages) into a GBA cartridge with `input` (the puzzle input) embedded.
 * Calls plat_rom with the finished ROM, or plat_err + plat_fail on error. */
void ts_compile(const char *name, const char *src, int srclen, const char *input, int inlen);

#endif
