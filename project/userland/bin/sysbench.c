/* sysbench [n]: what a system call costs - ring 3 to the kernel and back.
 * Two kinds: one the CPU a program runs on can answer itself (getpid), and
 * one only CPU 0 can (getcwd), which on a machine with more CPUs means going
 * to CPU 0 and back each time. */
#include <nyrf.h>

static uint64_t timed(long n, int slow)
{
    char           cwd[64];
    const uint64_t t0 = uptime_ns();
    for (long i = 0; i < n; i++) {
        if (slow) {
            getcwd(cwd, sizeof(cwd));
        } else {
            getpid();
        }
    }
    return uptime_ns() - t0;
}

int main(int argc, char **argv)
{
    const long n = argc > 1 ? atol(argv[1]) : 200000;
    if (n < 10) {
        puts("usage: sysbench [n], 10 or more");
        return 2;
    }
    timed(1000, 0);
    const uint64_t fast = timed(n, 0), slow = timed(n / 10, 1);
    printf("%ld system calls in %lu ms: %lu ns each, there and back\n", n, (unsigned long)(fast / 1000000),
           (unsigned long)(fast / (uint64_t)n));
    printf("%ld that only CPU 0 answers: %lu ns each\n", n / 10, (unsigned long)(slow / (uint64_t)(n / 10)));
    return 0;
}
