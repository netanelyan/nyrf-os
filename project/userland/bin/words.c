/* words [file...]: lines, words and bytes - read through system calls.
 * With no file, what comes in: a pipe, or "< file". */
#include <nyrf.h>

int main(int argc, char **argv)
{
    if (argc < 2 && isatty(0)) {
        puts("usage: words file...   or   command | words");
        return 2;
    }
    int status = 0;
    for (int f = argc < 2 ? 0 : 1; f < argc || f == 0; f++) {
        const int fd = f == 0 ? 0 : open(argv[f], O_READ);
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
        if (f != 0) {
            close(fd);
        }
        printf("%8ld %8ld %8ld %s\n", lines, words, bytes, f == 0 ? "" : argv[f]);
        if (f == 0) {
            break;
        }
    }
    return status;
}
