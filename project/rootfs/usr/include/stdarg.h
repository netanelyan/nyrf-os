#ifndef _STDARG_H
#define _STDARG_H
/* nyrf's, for cc: every argument is pushed as eight bytes, so a va_list
 * is a pointer that walks them. */
typedef char *va_list;
#define va_start(ap, last) ((ap) = (char *)&(last) + 8)
#define va_arg(ap, type)   (*(type *)(((ap) += 8) - 8))
#define va_end(ap)         ((void)0)
#define va_copy(dst, src)  ((dst) = (src))
#endif
