/* Luaj (Jordan's Lua): Lua's syntax with Erlang's semantics, compiled to
 * Core Erlang, which erlc turns into BEAM bytecode.
 *
 * The compiler is freestanding: no libc. Each host (native CLI, wasm)
 * supplies these functions.
 */
#ifndef LUAJ_H
#define LUAJ_H

/* Append bytes to the compiled Core Erlang. */
void plat_out(const char *buf, int len);
/* Write an error message. */
void plat_err(const char *buf, int len);
/* Abort the compile. Must not return. */
_Noreturn void plat_fail(void);

/* Compile the program in the file `name` (for example "part1.luaj", which
 * becomes the module part1). Returns normally on success; calls plat_fail on
 * error. */
void luaj_compile(const char *name, const char *src, int len);

#endif
