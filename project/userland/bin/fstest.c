/* fstest: the file system calls, each tried and checked - stat, mkdir,
 * chdir, lseek, rename and unlink - in a directory of its own under /tmp,
 * which it removes again. Prints "fstest: ok" and exits 0 if all held. */

#include <nyrf.h>

static int failed;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("fstest: FAILED %s\n", what);
        failed = 1;
    }
}

int main(void)
{
    stat_t st;
    char   buf[64];
    mkdir("/tmp");
    check(mkdir("/tmp/fstest") == 0, "mkdir");
    check(stat("/tmp/fstest", &st) == 0 && st.type == 2, "stat of a directory");
    check(chdir("/tmp/fstest") == 0, "chdir");
    check(getcwd(buf, sizeof(buf)) > 0 && strcmp(buf, "/tmp/fstest") == 0, "getcwd after chdir");

    int fd = open("a.txt", O_WRITE); /* relative: to the new directory */
    check(fd >= 0, "open for writing");
    check(write(fd, "hello, world", 12) == 12, "write");
    check(lseek(fd, 7, SEEK_SET) == 7, "lseek to set");
    check(write(fd, "WORLD", 5) == 5, "write after lseek");
    check(lseek(fd, 0, SEEK_END) == 12, "lseek to the end");
    close(fd);

    check(stat("/tmp/fstest/a.txt", &st) == 0 && st.type == 1 && st.size == 12, "stat of a file");
    fd = open("a.txt", O_READ);
    long n = read(fd, buf, sizeof(buf) - 1);
    buf[n > 0 ? n : 0] = '\0';
    check(strcmp(buf, "hello, WORLD") == 0, "what was written");
    check(lseek(fd, -5, SEEK_END) == 7, "lseek back from the end");
    n = read(fd, buf, 5);
    check(n == 5 && memcmp(buf, "WORLD", 5) == 0, "read after lseek");
    check(unlink("a.txt") < 0, "unlink refuses an open file");
    close(fd);

    check(rename("a.txt", "b.txt") == 0, "rename");
    check(stat("a.txt", &st) < 0 && stat("b.txt", &st) == 0, "the old name gone, the new there");
    check(unlink("/tmp/fstest") < 0, "unlink refuses a directory with files");
    check(unlink("b.txt") == 0, "unlink a file");
    check(chdir("/") == 0 && unlink("/tmp/fstest") == 0, "unlink an empty directory");
    check(stat("/tmp/fstest", &st) < 0, "gone");
    check(chdir("/no/such/place") < 0, "chdir to nowhere");
    check(lseek(1, 0, SEEK_SET) < 0, "no seeking on the terminal");

    printf("fstest: %s\n", failed ? "FAILED" : "ok");
    return failed;
}
