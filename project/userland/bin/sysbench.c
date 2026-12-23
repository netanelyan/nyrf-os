/* sysbench: what a system call costs - ring 3 to the kernel and back. */
#include <nyrf.h>

int main(int argc, char **argv)
{
    const long n = argc > 1 ? atol(argv[1]) : 200000;
    getpid();
    const uint64_t t0 = uptime_ns();
    for (long i = 0; i < n; i++) {
        getpid();
    }
    const uint64_t ns = uptime_ns() - t0;
    printf("%ld system calls in %lu ms: %lu ns each, there and back\n", n, (unsigned long)(ns / 1000000),
           (unsigned long)(ns / (uint64_t)n));
    return 0;
}
