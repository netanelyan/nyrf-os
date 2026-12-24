/* stdio.h: printf's conversions and flags, sscanf, and files - written,
 * read back, sought in, a line and a character at a time. */
#include "check.h"
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

int main(void)
{
    /* printf */
    CHECK_FMT("42|-42|+42| 42", "%d|%d|%+d|% d", 42, -42, 42, 42);
    CHECK_FMT("[   42][42   ][00042]", "[%5d][%-5d][%05d]", 42, 42, 42);
    CHECK_FMT("[  042][-0042]", "[%5.3d][%05d]", 42, -42);
    CHECK_FMT("ff FF 0xff 0XFF 377 0377", "%x %X %#x %#X %o %#o", 255, 255, 255, 255, 255, 255);
    CHECK_FMT("4294967295 18446744073709551615", "%u %lu", UINT_MAX, ULONG_MAX);
    CHECK_FMT("-9223372036854775808", "%lld", LLONG_MIN);
    CHECK_FMT("-2147483648", "%d", INT_MIN);
    CHECK_FMT("65535 255 -1", "%hu %hhu %hhd", 65535, 255, 255);
    CHECK_FMT("12345678901", "%zu", (size_t)12345678901);
    CHECK_FMT("[abc][  abc][abc  ][ab]", "[%s][%5s][%-5s][%.2s]", "abc", "abc", "abc", "abc");
    CHECK_FMT("(null)", "%s", (char *)NULL);
    CHECK_FMT("x|  y|z  ", "%c|%3c|%-3c", 'x', 'y', 'z');
    CHECK_FMT("100%", "%d%%", 100);
    CHECK_FMT("[    7]", "[%*d]", 5, 7);
    CHECK_FMT("[7    ]", "[%-*d]", 5, 7);
    CHECK_FMT("[3.14]", "[%.*f]", 2, 3.14159);
    CHECK_FMT("", "%.0d", 0);
    CHECK_FMT("0x1234", "%p", (void *)0x1234);
    CHECK_FMT("1 2 3", "%d %ld %lld", 1, 2L, 3LL);
    CHECK_FMT("1e+06", "%g", 1e6);
    char small[5];
    int  want = snprintf(small, sizeof small, "%s", "truncated");
    CHECK_INT(want, 9);
    CHECK_STR(small, "trun");
    CHECK_INT(snprintf(NULL, 0, "%d", 12345), 5);
    int  n1, n2;
    char out[32];
    sprintf(out, "ab%ncdef%n", &n1, &n2);
    CHECK(n1 == 2 && n2 == 6);
    char *dyn;
    CHECK_INT(asprintf(&dyn, "%s-%d", "dyn", 7), 5);
    CHECK_STR(dyn, "dyn-7");
    free(dyn);

    /* sscanf */
    int    a, b;
    char   word[16];
    double d;
    float  f;
    CHECK_INT(sscanf("12 34", "%d %d", &a, &b), 2);
    CHECK(a == 12 && b == 34);
    CHECK_INT(sscanf("x=5, y=-6", "x=%d, y=%d", &a, &b), 2);
    CHECK(a == 5 && b == -6);
    CHECK_INT(sscanf("  word  3.5", "%15s %lf", word, &d), 2);
    CHECK_STR(word, "word");
    CHECK(d == 3.5);
    CHECK_INT(sscanf("2.25", "%f", &f), 1);
    CHECK(f == 2.25f);
    CHECK_INT(sscanf("ff 0x10 017", "%x %i %i", &a, &b, &n1), 3);
    CHECK(a == 255 && b == 16 && n1 == 15);
    CHECK_INT(sscanf("abc", "%d", &a), 0);
    CHECK_INT(sscanf("", "%d", &a), EOF);
    char  set[16];
    CHECK_INT(sscanf("hello123", "%[a-z]%d", set, &a), 2);
    CHECK_STR(set, "hello");
    CHECK_INT(a, 123);
    CHECK_INT(sscanf("key:value", "%[^:]:%s", set, word), 2);
    CHECK_STR(set, "key");
    CHECK_STR(word, "value");
    char c3[3];
    CHECK_INT(sscanf("xyz", "%3c", c3), 1);
    CHECK(c3[0] == 'x' && c3[2] == 'z');
    CHECK_INT(sscanf("12345", "%2d%3d", &a, &b), 2);
    CHECK(a == 12 && b == 345);
    CHECK_INT(sscanf("1 2", "%*d %d", &a), 1);
    CHECK_INT(a, 2);
    long          l;
    unsigned long ul;
    CHECK_INT(sscanf("-9000000000 18000000000000000000", "%ld %lu", &l, &ul), 2);
    CHECK(l == -9000000000L && ul == 18000000000000000000UL);
    int consumed;
    CHECK_INT(sscanf("42abc", "%d%n", &a, &consumed), 1);
    CHECK_INT(consumed, 2);
    /* a number is read as far as it can still be one, and a prefix that is
     * not one is a matching failure: C's own "100ergs" */
    CHECK_INT(sscanf("100ergs", "%lf%15s", &d, word), 0);
    CHECK_INT(sscanf("1e+5x", "%lf%15s", &d, word), 2);
    CHECK(d == 1e5);
    CHECK_STR(word, "x");
    CHECK_INT(sscanf("0x1.8p1q", "%lf%15s", &d, word), 2);
    CHECK(d == 3.0);
    CHECK_INT(sscanf("3.14.15", "%lf%15s", &d, word), 2);
    CHECK_STR(word, ".15");
    CHECK_INT(sscanf("infinity!", "%lf%15s", &d, word), 2);
    CHECK(d > 1e308);
    CHECK_INT(sscanf("infix", "%lf", &d), 0);

    /* files */
    const char *path = "/tmp/cc-stdio-test.txt";
    FILE       *fp   = fopen(path, "w");
    CHECK(fp != NULL);
    fprintf(fp, "line one\n");
    fputs("line two\n", fp);
    fputc('3', fp);
    fputc('\n', fp);
    fwrite("bytes", 1, 5, fp);
    CHECK_INT(fclose(fp), 0);
    fp = fopen(path, "r");
    CHECK(fp != NULL);
    char line[64];
    CHECK(fgets(line, sizeof line, fp) != NULL);
    CHECK_STR(line, "line one\n");
    CHECK(fgets(line, sizeof line, fp) != NULL);
    CHECK_STR(line, "line two\n");
    CHECK_INT(fgetc(fp), '3');
    CHECK_INT(fgetc(fp), '\n');
    char five[6] = { 0 };
    CHECK_INT(fread(five, 1, 5, fp), 5);
    CHECK_STR(five, "bytes");
    CHECK_INT(fgetc(fp), EOF);
    CHECK(feof(fp));
    rewind(fp);
    CHECK(!feof(fp));
    CHECK_INT(fgetc(fp), 'l');
    CHECK_INT(ungetc('L', fp), 'L');
    CHECK_INT(fgetc(fp), 'L');
    CHECK_INT(ftell(fp), 1);
    /* more than C promises: the last given back comes first */
    CHECK_INT(ungetc('b', fp), 'b');
    CHECK_INT(ungetc('a', fp), 'a');
    CHECK_INT(fgetc(fp), 'a');
    CHECK_INT(fgetc(fp), 'b');
    CHECK_INT(ftell(fp), 1);
    CHECK_INT(fseek(fp, 5, SEEK_SET), 0);
    CHECK(fgets(line, sizeof line, fp) != NULL);
    CHECK_STR(line, "one\n");
    CHECK_INT(fseek(fp, -5, SEEK_END), 0);
    CHECK(fgets(line, sizeof line, fp) != NULL);
    CHECK_STR(line, "bytes");
    fclose(fp);
    fp = fopen(path, "a");
    fprintf(fp, "!");
    fclose(fp);
    fp = fopen(path, "r");
    fseek(fp, 0, SEEK_END);
    CHECK_INT(ftell(fp), 26);
    fclose(fp);
    fp = fopen(path, "r");
    char  *gl  = NULL;
    size_t cap = 0;
    int    lines = 0;
    while (getline(&gl, &cap, fp) > 0) {
        lines++;
    }
    CHECK_INT(lines, 4);
    free(gl);
    fclose(fp);
    fp = fopen(path, "r");
    char w1[16], w2[16];
    int  num;
    CHECK_INT(fscanf(fp, "%15s %15s %d", w1, w2, &num), 2); /* "line one" then "line" is not a number */
    fclose(fp);
    CHECK_INT(remove(path), 0);
    CHECK(fopen(path, "r") == NULL);
    CHECK_INT(errno, ENOENT);

    /* a large file, past the buffer, a character at a time and in blocks */
    fp = fopen(path, "w");
    for (int i = 0; i < 20000; i++) {
        fputc('a' + i % 26, fp);
    }
    fclose(fp);
    fp    = fopen(path, "r");
    int ok = 1, k = 0, c;
    while ((c = fgetc(fp)) != EOF) {
        ok &= c == 'a' + k % 26;
        k++;
    }
    CHECK(ok && k == 20000);
    fclose(fp);
    fp = fopen(path, "r");
    static char blob[20000];
    CHECK_INT(fread(blob, 1, sizeof blob, fp), 20000);
    CHECK(blob[19999] == 'a' + 19999 % 26);
    fclose(fp);
    remove(path);
    return done("stdio");
}
