#ifndef _STDIO_H
#define _STDIO_H
#include <stddef.h>
#include <stdarg.h>
/* A FILE is a file descriptor in disguise: stdin, stdout and stderr are 0, 1
 * and 2 (stderr is the terminal too), fopen's are the ones open() gives. */
typedef struct _FILE FILE;
#define stdin  ((FILE *)1)
#define stdout ((FILE *)2)
#define stderr ((FILE *)3)
#define EOF    (-1)
int   printf(const char *fmt, ...);
int   sprintf(char *buf, const char *fmt, ...);
int   snprintf(char *buf, size_t cap, const char *fmt, ...);
int   vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);
int   vprintf(const char *fmt, va_list ap);
int   fprintf(FILE *f, const char *fmt, ...);
int   vfprintf(FILE *f, const char *fmt, va_list ap);
int   puts(const char *s);
int   fputs(const char *s, FILE *f);
int   putchar(int c);
int   fputc(int c, FILE *f);
int   putc(int c, FILE *f);
int   getchar(void);
int   fgetc(FILE *f);
char *fgets(char *buf, int cap, FILE *f);
FILE *fopen(const char *path, const char *mode);
int   fclose(FILE *f);
size_t fread(void *p, size_t size, size_t n, FILE *f);
size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
int   fflush(FILE *f);
int   feof(FILE *f);
#endif
