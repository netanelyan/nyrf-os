#ifndef _STDLIB_H
#define _STDLIB_H
#include <stddef.h>
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX     2147483647
#define MB_CUR_MAX   4
typedef struct {
    int quot, rem;
} div_t;
typedef struct {
    long quot, rem;
} ldiv_t;
typedef struct {
    long long quot, rem;
} lldiv_t;

void  *malloc(size_t n);
void  *calloc(size_t n, size_t size);
void  *realloc(void *p, size_t n);
void  *reallocarray(void *p, size_t n, size_t size);
void  *aligned_alloc(size_t align, size_t n);
void   free(void *p);
void   exit(int status);
void   _Exit(int status);
void   abort(void);
int    atexit(void (*fn)(void));
char  *getenv(const char *name);
int    setenv(const char *name, const char *value, int overwrite);
int    unsetenv(const char *name);
int    system(const char *command);

int           atoi(const char *s);
long          atol(const char *s);
long long     atoll(const char *s);
double        atof(const char *s);
long          strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
long long     strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
double        strtod(const char *s, char **end);
float         strtof(const char *s, char **end);
long double   strtold(const char *s, char **end);

int       abs(int x);
long      labs(long x);
long long llabs(long long x);
div_t     div(int n, int d);
ldiv_t    ldiv(long n, long d);
lldiv_t   lldiv(long long n, long long d);
int       rand(void);
void      srand(unsigned int seed);
int       rand_r(unsigned int *seed);
long      random(void);
void      srandom(unsigned int seed);

void  qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
#endif
