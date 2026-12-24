/* fputest: are a program's floating-point registers its own?
 *
 * It fills the sixteen SSE registers and two of the x87's with values of
 * its own, spins with them in place - long enough for the timer to take the
 * CPU away and give it to another program - and reads them back. It sets a
 * rounding mode of its own in MXCSR and checks that it stays. With copies
 * of itself started beside it (spawn), they share the CPUs, so a register
 * that comes back changed is another program's leaking in.
 *
 *   fputest [copies [seconds]]     6 copies and 3 seconds if not said
 *
 * It checks the math library on the way: identities that hold to the last
 * few bits if sin, exp, log, atan and pow are right. */

#include <nyrf.h>

static int hold(uint64_t seed, uint64_t spins)
{
    uint64_t       out[18];
    const int64_t  x1 = (int64_t)(seed ^ 0x5555555555ULL), x2 = (int64_t)(seed + 77);
    __asm__ __volatile__(
        "mov %[seed], %%rax\n\t"
        "movq %%rax, %%xmm0\n\t"  "inc %%rax\n\t" "movq %%rax, %%xmm1\n\t"  "inc %%rax\n\t"
        "movq %%rax, %%xmm2\n\t"  "inc %%rax\n\t" "movq %%rax, %%xmm3\n\t"  "inc %%rax\n\t"
        "movq %%rax, %%xmm4\n\t"  "inc %%rax\n\t" "movq %%rax, %%xmm5\n\t"  "inc %%rax\n\t"
        "movq %%rax, %%xmm6\n\t"  "inc %%rax\n\t" "movq %%rax, %%xmm7\n\t"  "inc %%rax\n\t"
        "movq %%rax, %%xmm8\n\t"  "inc %%rax\n\t" "movq %%rax, %%xmm9\n\t"  "inc %%rax\n\t"
        "movq %%rax, %%xmm10\n\t" "inc %%rax\n\t" "movq %%rax, %%xmm11\n\t" "inc %%rax\n\t"
        "movq %%rax, %%xmm12\n\t" "inc %%rax\n\t" "movq %%rax, %%xmm13\n\t" "inc %%rax\n\t"
        "movq %%rax, %%xmm14\n\t" "inc %%rax\n\t" "movq %%rax, %%xmm15\n\t"
        "fildq %[x1]\n\t"
        "fildq %[x2]\n\t"
        "1:\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        "movq %%xmm0, 0(%[o])\n\t"   "movq %%xmm1, 8(%[o])\n\t"   "movq %%xmm2, 16(%[o])\n\t"
        "movq %%xmm3, 24(%[o])\n\t"  "movq %%xmm4, 32(%[o])\n\t"  "movq %%xmm5, 40(%[o])\n\t"
        "movq %%xmm6, 48(%[o])\n\t"  "movq %%xmm7, 56(%[o])\n\t"  "movq %%xmm8, 64(%[o])\n\t"
        "movq %%xmm9, 72(%[o])\n\t"  "movq %%xmm10, 80(%[o])\n\t" "movq %%xmm11, 88(%[o])\n\t"
        "movq %%xmm12, 96(%[o])\n\t" "movq %%xmm13, 104(%[o])\n\t" "movq %%xmm14, 112(%[o])\n\t"
        "movq %%xmm15, 120(%[o])\n\t"
        "fistpq 128(%[o])\n\t"
        "fistpq 136(%[o])\n\t"
        : [n] "+r"(spins)
        : [seed] "r"(seed), [o] "r"(out), [x1] "m"(x1), [x2] "m"(x2)
        : "rax", "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9",
          "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
    for (int i = 0; i < 16; i++) {
        if (out[i] != seed + (uint64_t)i) {
            return 0;
        }
    }
    return (int64_t)out[16] == x2 && (int64_t)out[17] == x1;
}

static uint32_t get_mxcsr(void)
{
    uint32_t m;
    __asm__ __volatile__("stmxcsr %0" : "=m"(m));
    return m;
}

static void set_mxcsr(uint32_t m)
{
    __asm__ __volatile__("ldmxcsr %0" : : "m"(m));
}

/* Within a few units in the last place: 1e-12 of the size. */
static int near(double a, double b)
{
    const double d = fabs(a - b), m = fabs(b) > 1 ? fabs(b) : 1;
    return d <= 1e-12 * m;
}

static int math_ok(void)
{
    int bad = 0;
    for (double x = -20; x <= 20; x += 0.37) {
        const double s = sin(x), c = cos(x);
        bad += !near(s * s + c * c, 1.0);
        bad += !near(sin(2 * x), 2 * s * c);
        bad += !near(exp(log(fabs(x) + 0.5)), fabs(x) + 0.5);
        bad += !near(tan(atan(x)), x);
    }
    bad += !near(4 * atan(1), M_PI);
    bad += !near(pow(2, 0.5), M_SQRT2);
    bad += !near(exp(1), M_E);
    bad += !near(log10(1e10), 10);
    bad += !near(sqrt(1e10), 1e5);
    bad += !near(atan2(-1, -1), -3 * M_PI / 4);
    bad += !near(strtod("6.02214076e23", NULL), 6.02214076e23);
    return bad == 0;
}

static int run(int seconds, int quiet)
{
    const int      pid  = getpid();
    const uint32_t mode = 0x1F80 | ((uint32_t)(pid % 4) << 13); /* a rounding mode of its own */
    set_mxcsr(mode);
    uint64_t       rounds = 0, changed = 0, lost_mode = 0;
    const uint64_t end    = uptime_ns() + (uint64_t)seconds * 1000000000ULL;
    while (uptime_ns() < end) {
        const uint64_t seed = ((uint64_t)pid * 0x9E3779B97F4A7C15ULL + rounds * 1000) & 0x3FFFFFFFFFFFFFFFULL;
        changed += !hold(seed, 20000000);
        lost_mode += get_mxcsr() != mode;
        rounds++;
    }
    set_mxcsr(0x1F80); /* round to nearest again, for the math and the printing */
    const int good = changed == 0 && lost_mode == 0;
    if (!quiet || !good) {
        printf("  pid %d: %lu rounds, %lu with a register changed, rounding mode %u %s\n", pid, rounds, changed,
               (pid % 4), lost_mode == 0 ? "kept" : "LOST");
    }
    return good ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[1], "-child") == 0) {
        return run(atoi(argv[2]), 0);
    }
    const int copies  = argc > 1 ? atoi(argv[1]) : 6;
    const int seconds = argc > 2 ? atoi(argv[2]) : 3;
    sysinfo_t si;
    sysinfo(&si);
    printf("fputest: %d programs for %d s, sharing the CPUs\n", copies + 1, seconds);
    char  secs[12];
    snprintf(secs, sizeof(secs), "%d", seconds);
    char *child[] = { "fputest", "-child", secs, NULL };
    int   started = 0;
    for (int i = 0; i < copies; i++) {
        started += spawn("fputest", child) > 0;
    }
    int bad = run(seconds, 0);
    for (int i = 0; i < started; i++) {
        int status = 0;
        if (wait(-1, &status) > 0 && status != 0) {
            bad++;
        }
    }
    const int math = math_ok();
    printf("math library: %s\n", math ? "sin, cos, tan, atan, exp, log, pow, sqrt, strtod agree with themselves" : "WRONG");
    /* Basel's sum to N terms, and its tail past N (Euler and Maclaurin): pi^2/6. */
    double    basel = 0;
    const int N     = 100000;
    for (int k = N; k >= 1; k--) {
        basel += 1.0 / ((double)k * k);
    }
    basel += 1.0 / N - 1.0 / (2.0 * N * N) + 1.0 / (6.0 * N * N * N);
    printf("1/1 + 1/4 + 1/9 + ... = %.15f\n               pi^2/6 = %.15f\n", basel, M_PI * M_PI / 6);
    if (started < copies) {
        printf("fputest: only %d of %d copies started\n", started, copies);
    }
    printf("%s\n", bad == 0 && math ? "fputest: every register came back as it was left" : "fputest: FAILED");
    return bad == 0 && math ? 0 : 1;
}
