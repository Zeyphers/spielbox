/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the declarations Cinnamon expects from a hosted C
 * library. The player has no libc, so the engine carries its own stdio,
 * strings and math; this header is force-included before every Cinnamon
 * source so its references compile.
 ****************************************************************************/

#ifndef UT_CINNAMON_COMPAT_H
#define UT_CINNAMON_COMPAT_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* The firmware builds with -ffreestanding, which makes every memcpy and
 * memset a library call. Most of the engine's are a few bytes (a bytecode
 * word on every instruction, a float's bits), which the builtins make a
 * load or a store; a size known only at run time still calls the
 * firmware's. */
#if defined(__GNUC__) && !defined(memcpy)
#define memcpy(d, s, n) __builtin_memcpy((d), (s), (n))
#define memset(d, c, n) __builtin_memset((d), (c), (n))
#endif

#ifndef SEEK_SET
#define SEEK_SET 0
#endif
#ifndef SEEK_CUR
#define SEEK_CUR 1
#endif
#ifndef SEEK_END
#define SEEK_END 2
#endif
#ifndef EOF
#define EOF (-1)
#endif

/* Rockbox's stdio has no buffering modes; setvbuf() ignores them. */
#ifndef _IOFBF
#define _IOFBF 0
#endif
#ifndef _IOLBF
#define _IOLBF 1
#endif
#ifndef _IONBF
#define _IONBF 2
#endif

#ifndef SIMULATOR
typedef void FILE;

FILE *fopen(const char *path, const char *mode);
int fclose(FILE *stream);
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
int fseek(FILE *stream, long offset, int whence);
long ftell(FILE *stream);
int fgetc(FILE *stream);
char *fgets(char *s, int size, FILE *stream);
int fputc(int c, FILE *stream);
int fputs(const char *s, FILE *stream);
int feof(FILE *stream);
int ferror(FILE *stream);
int fflush(FILE *stream);
int setvbuf(FILE *stream, char *buf, int mode, size_t size);
void rewind(FILE *stream);
int fileno(FILE *stream);
int remove(const char *path);
int rename(const char *oldpath, const char *newpath);

void exit(int status) __attribute__((noreturn));
void abort(void) __attribute__((noreturn));

char *getenv(const char *name);

char *strdup(const char *s);
char *strtok_r(char *str, const char *delim, char **saveptr);
size_t strspn(const char *s, const char *accept);
char *strncat(char *dest, const char *src, size_t n);
void *memmove(void *dest, const void *src, size_t n);
float strtof(const char *nptr, char **endptr);
double strtod(const char *nptr, char **endptr);
double atof(const char *nptr);
void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *));

float fabsf(float x);
double fabs(double x);
float floorf(float x);
double floor(double x);
float ceilf(float x);
double ceil(double x);
float truncf(float x);
double trunc(double x);
float roundf(float x);
double round(double x);
float sqrtf(float x);
double sqrt(double x);
float sinf(float x);
double sin(double x);
float cosf(float x);
double cos(double x);
float tanf(float x);
double tan(double x);
float asinf(float x);
double asin(double x);
float acosf(float x);
double acos(double x);
float atanf(float x);
double atan(double x);
float atan2f(float y, float x);
double atan2(double y, double x);
float fmodf(float x, float y);
double fmod(double x, double y);
float powf(float x, float y);
double pow(double x, double y);
float expf(float x);
double exp(double x);
float logf(float x);
double log(double x);
float log2f(float x);
double log2(double x);
float log10f(float x);
double log10(double x);
float fmaxf(float x, float y);
double fmax(double x, double y);
float fminf(float x, float y);
double fmin(double x, double y);
float nextafterf(float x, float y);
double nextafter(double x, double y);
float copysignf(float x, float y);
double copysign(double x, double y);
float ldexpf(float x, int exp);
double ldexp(double x, int exp);
float frexpf(float x, int *exp);
double frexp(double x, int *exp);
#endif /* !SIMULATOR */

/* sinf and cosf of one angle, with one reduction (ut_math.c). */
void ut_sincosf(float x, float *s, float *c);

#endif /* UT_CINNAMON_COMPAT_H */
