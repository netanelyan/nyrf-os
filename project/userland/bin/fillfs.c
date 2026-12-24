/* fillfs: fills a disk until it is full, and says what each write
 * returned - for the full-disk path of the filesystem underneath.
 *
 *   fillfs [path] [MiB]     default ~/fill.bin, until a write fails */

#include <nyrf.h>

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/home/root/fill.bin";
    const long  most = argc > 2 ? atol(argv[2]) : 1 << 20;
    static char block[1 << 20];
    memset(block, 'x', sizeof(block));
    const int fd = open(path, O_WRITE);
    if (fd < 0) {
        printf("fillfs: %s: cannot open (%d)\n", path, fd);
        return 1;
    }
    long           total = 0;
    const uint64_t t0    = uptime_ns();
    for (long i = 0; i < most; i++) {
        const long n = write(fd, block, sizeof(block));
        if (n != (long)sizeof(block)) {
            printf("fillfs: write %ld returned %ld\n", i, n);
            if (n > 0) {
                total += n;
            }
            break;
        }
        total += n;
    }
    close(fd);
    const uint64_t ms = (uptime_ns() - t0) / 1000000;
    printf("fillfs: %ld KiB in %lu ms\n", total / 1024, (unsigned long)ms);
    return 0;
}
