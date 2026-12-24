#ifndef _STDARG_H
#define _STDARG_H
/* nyrf's, for cc: every argument is pushed in slots of eight bytes - a
 * struct in as many as it needs - so a va_list is a pointer that walks
 * them, starting past the last named parameter. */
typedef char *va_list;
typedef char *__gnuc_va_list;
#define __va_slot(type)    ((sizeof(type) + 7) & ~7UL)
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type)   (*(type *)(((ap) += __va_slot(type)) - __va_slot(type)))
#define va_end(ap)         ((void)(ap))
#define va_copy(dst, src)  ((dst) = (src))
#define __va_copy(dst, src) ((dst) = (src))
#endif
