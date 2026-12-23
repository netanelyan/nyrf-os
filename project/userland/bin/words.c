/* words file...: lines, words and bytes - read through system calls. */
#include <nyrf.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        puts("usage: words file...");
        return 2;
    }
    int status = 0;
    for (int f = 1; f < argc; f++) {
        const int fd = open(argv[f], O_READ);
        if (fd < 0) {
            printf("words: %s: cannot open it\n", argv[f]);
            status = 1;
            continue;
        }
        char buf[2048];
        long lines = 0, words = 0, bytes = 0, n;
        int  in_word = 0;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            bytes += n;
            for (long i = 0; i < n; i++) {
                const char c = buf[i];
                lines += c == '\n';
                const int space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
                words += !space && !in_word;
                in_word = !space;
            }
        }
        close(fd);
        printf("%8ld %8ld %8ld %s\n", lines, words, bytes, argv[f]);
    }
    return status;
}
