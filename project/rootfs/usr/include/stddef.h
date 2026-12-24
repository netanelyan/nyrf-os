#ifndef _STDDEF_H
#define _STDDEF_H
/* nyrf's, for cc: sizes and NULL. */
typedef unsigned long size_t;
typedef long          ssize_t;
typedef long          ptrdiff_t;
#define NULL ((void *)0)
#define offsetof(type, member) ((size_t) & ((type *)0)->member)
#endif
