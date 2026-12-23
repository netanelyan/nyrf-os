/* primes [n]: the primes below n, by the sieve of Eratosthenes, timed - memory
 * from malloc, and as much CPU as the scheduler gives a program. */
#include <nyrf.h>

int main(int argc, char **argv)
{
    const long n = argc > 1 ? atol(argv[1]) : 10000000;
    if (n < 2 || n > 200000000) {
        puts("usage: primes [n], 2 to 200000000");
        return 2;
    }
    uint8_t *composite = calloc((size_t)n, 1);
    if (composite == NULL) {
        puts("primes: not enough memory");
        return 1;
    }
    const uint64_t t0    = uptime_ns();
    long           count = 0, last = 0;
    for (long i = 2; i < n; i++) {
        if (composite[i]) {
            continue;
        }
        count++, last = i;
        for (long j = i * i; j < n && i < 3037000499L; j += i) {
            composite[j] = 1;
        }
    }
    const uint64_t ms = (uptime_ns() - t0) / 1000000;
    printf("%ld primes below %ld, the largest %ld; %lu ms\n", count, n, last, (unsigned long)ms);
    free(composite);
    return 0;
}
