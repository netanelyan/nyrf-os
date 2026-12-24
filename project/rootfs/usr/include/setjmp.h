#ifndef _SETJMP_H
#define _SETJMP_H
/* cc's own: setjmp keeps rbp, rsp and where it was, longjmp puts them
 * back - every other register is the caller's to lose across a call in
 * cc's convention, so nothing else needs keeping. A local changed after
 * setjmp and read after the longjmp should be volatile, as C says. */
typedef long jmp_buf[8];
typedef long sigjmp_buf[8];
#define setjmp(b)       __builtin_setjmp(b)
#define sigsetjmp(b, m) __builtin_setjmp(b)
#define _setjmp(b)      __builtin_setjmp(b)
void longjmp(jmp_buf b, int v);
void siglongjmp(sigjmp_buf b, int v);
void _longjmp(jmp_buf b, int v);
#endif
