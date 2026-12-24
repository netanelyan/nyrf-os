#ifndef _STDIO_H
#define _STDIO_H
#include <stddef.h>
#include <stdarg.h>
/* Streams over nyrf's file descriptors, each with a buffer: stdout is
 * written a line at a time, stderr at once, a file when its buffer fills
 * or it is closed. Whatever stdout holds goes out before the program reads
 * the terminal, waits, starts another program or ends, so its order with
 * the rest is kept. */
typedef struct _FILE FILE;
typedef long         fpos_t;
extern FILE         *stdin, *stdout, *stderr;
#define stdin  stdin
#define stdout stdout
#define stderr stderr
#define EOF          (-1)
#define BUFSIZ       4096
#define FOPEN_MAX    16
#define FILENAME_MAX 256
#define L_tmpnam     32
#define TMP_MAX      10000
#define _IOFBF       0
#define _IOLBF       1
#define _IONBF       2
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

int    printf(const char *fmt, ...);
int    fprintf(FILE *f, const char *fmt, ...);
int    sprintf(char *buf, const char *fmt, ...);
int    snprintf(char *buf, size_t cap, const char *fmt, ...);
int    dprintf(int fd, const char *fmt, ...);
int    vprintf(const char *fmt, va_list ap);
int    vfprintf(FILE *f, const char *fmt, va_list ap);
int    vsprintf(char *buf, const char *fmt, va_list ap);
int    vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);
int    vdprintf(int fd, const char *fmt, va_list ap);
int    asprintf(char **out, const char *fmt, ...);
int    vasprintf(char **out, const char *fmt, va_list ap);
int    scanf(const char *fmt, ...);
int    fscanf(FILE *f, const char *fmt, ...);
int    sscanf(const char *s, const char *fmt, ...);
int    vscanf(const char *fmt, va_list ap);
int    vfscanf(FILE *f, const char *fmt, va_list ap);
int    vsscanf(const char *s, const char *fmt, va_list ap);

int    puts(const char *s);
int    fputs(const char *s, FILE *f);
int    putchar(int c);
int    fputc(int c, FILE *f);
int    putc(int c, FILE *f);
int    getchar(void);
int    fgetc(FILE *f);
int    getc(FILE *f);
int    ungetc(int c, FILE *f);
char  *fgets(char *buf, int cap, FILE *f);
char  *gets(char *buf); /* no bound on the line: use fgets */
long   getline(char **line, size_t *cap, FILE *f);
long   getdelim(char **line, size_t *cap, int delim, FILE *f);

FILE  *fopen(const char *path, const char *mode);
FILE  *freopen(const char *path, const char *mode, FILE *f);
FILE  *fdopen(int fd, const char *mode);
FILE  *fmemopen(void *buf, size_t size, const char *mode);
FILE  *tmpfile(void);
char  *tmpnam(char *s);
int    fclose(FILE *f);
int    fflush(FILE *f);
size_t fread(void *p, size_t size, size_t n, FILE *f);
size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
int    fseek(FILE *f, long offset, int whence);
long   ftell(FILE *f);
void   rewind(FILE *f);
int    fgetpos(FILE *f, fpos_t *pos);
int    fsetpos(FILE *f, const fpos_t *pos);
int    feof(FILE *f);
int    ferror(FILE *f);
void   clearerr(FILE *f);
int    fileno(FILE *f);
void   setbuf(FILE *f, char *buf);
int    setvbuf(FILE *f, char *buf, int mode, size_t size);
void   perror(const char *s);
int    remove(const char *path);
#ifndef _NYRF_RENAME
#define _NYRF_RENAME
int    rename(const char *from, const char *to);
#endif
#endif
