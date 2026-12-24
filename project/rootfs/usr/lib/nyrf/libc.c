/* nyrf's C library for programs that cc compiles on nyrf: compiled with
 * each one, in the C cc takes, and only the parts a program uses are
 * kept in it. System calls are __syscall(number, ...), which cc makes
 * int 0x80; the numbers are the kernel's (include/kernel/proc.h).
 *
 *   sys.c     the system calls, exit and atexit, errno, setjmp, signals
 *   string.c  string.h and ctype.h
 *   stdlib.c  memory, numbers from text (exactly, for doubles), sorting
 *   stdio.c   streams with buffers, printf and scanf and their family
 *   math.c    math.h
 *   time.c    time.h, in UTC */

#include <nyrf.h>
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <time.h>
#include <assert.h>

#include "sys.c"
#include "string.c"
#include "stdlib.c"
#include "stdio.c"
#include "math.c"
#include "time.c"
