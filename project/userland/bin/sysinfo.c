/* sysinfo: the machine, as a program sees it - through one system call. */
#include <nyrf.h>

int main(void)
{
    sysinfo_t s;
    if (sysinfo(&s) != 0) {
        puts("sysinfo: the call failed");
        return 1;
    }
    const uint64_t secs = s.uptime_ns / 1000000000ULL;
    printf("\x1b[1m%s\x1b[0m\n", s.os);
    printf("  up       %lu:%02lu:%02lu\n", (unsigned long)(secs / 3600), (unsigned long)(secs / 60 % 60),
           (unsigned long)(secs % 60));
    printf("  memory   %lu MiB, %lu MiB free\n", (unsigned long)(s.mem_total >> 20), (unsigned long)(s.mem_free >> 20));
    printf("  tasks    %u, of them %u processes in user space\n", s.tasks, s.procs);
    printf("  the time %lu seconds since 1970\n", (unsigned long)time());
    return 0;
}
