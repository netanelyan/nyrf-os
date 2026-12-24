#ifndef _STRINGS_H
#define _STRINGS_H
#include <string.h>
#define bzero(p, n)      ((void)memset((p), 0, (n)))
#define bcopy(s, d, n)   ((void)memmove((d), (s), (n)))
#define bcmp(a, b, n)    memcmp((a), (b), (n))
#define index(s, c)      strchr((s), (c))
#define rindex(s, c)     strrchr((s), (c))
int ffs(int x);
#endif
