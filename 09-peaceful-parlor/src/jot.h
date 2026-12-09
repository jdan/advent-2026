/* Jot: an array language you can write in APL's glyphs or in English. */
#ifndef JOT_H
#define JOT_H

/* What the host provides. */
void plat_write(const char *buf, int len);
void plat_input(const char **buf, int *len);   /* all of stdin */
_Noreturn void plat_fail(void);

/* Run a program. name is for error messages. */
void jot_run(const char *name, const char *src, int len);
/* Write the program in glyphs, with one-letter names and no comments. */
void jot_terse(const char *name, const char *src, int len);

#endif
