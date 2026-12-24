/* string.h and ctype.h. */
#include "check.h"
#include <ctype.h>
#include <stdlib.h>
#include <strings.h>

int main(void)
{
    char buf[64];
    CHECK_INT(strlen(""), 0);
    CHECK_INT(strlen("hello"), 5);
    CHECK_INT(strnlen("hello", 3), 3);
    CHECK(strcmp("abc", "abd") < 0 && strcmp("b", "a") > 0 && strcmp("x", "x") == 0);
    CHECK(strcmp("ab", "abc") < 0);
    CHECK(strcmp("\xff", "a") > 0); /* compared as unsigned char */
    CHECK(strncmp("abcdef", "abcxyz", 3) == 0 && strncmp("abcdef", "abcxyz", 4) < 0);
    CHECK(strcasecmp("HeLLo", "hello") == 0 && strncasecmp("ABCx", "abcy", 3) == 0);
    strcpy(buf, "one");
    strcat(buf, "two");
    CHECK_STR(buf, "onetwo");
    strncat(buf, "threefour", 5);
    CHECK_STR(buf, "onetwothree");
    strncpy(buf, "ab", 5);
    CHECK(buf[0] == 'a' && buf[2] == 0 && buf[4] == 0);
    CHECK_STR(strchr("hello", 'l'), "llo");
    CHECK_STR(strrchr("hello", 'l'), "lo");
    CHECK(strchr("hello", 'z') == NULL);
    CHECK(strchr("hello", '\0') != NULL);
    CHECK_STR(strstr("needle in haystack", "hay"), "haystack");
    CHECK(strstr("abc", "") != NULL && strstr("abc", "d") == NULL);
    CHECK_INT(strspn("aabbcd", "ab"), 4);
    CHECK_INT(strcspn("hello, world", ",!"), 5);
    CHECK_STR(strpbrk("hello, world", " ,"), ", world");
    char  text[] = "a,b,,c";
    char *tok    = strtok(text, ",");
    int   ntok   = 0;
    char  joined[16] = "";
    while (tok != NULL) {
        strcat(joined, tok);
        ntok++;
        tok = strtok(NULL, ",");
    }
    CHECK_INT(ntok, 3);
    CHECK_STR(joined, "abc");
    char  text2[] = "x=1;y=2";
    char *save, *pair = strtok_r(text2, ";", &save);
    CHECK_STR(pair, "x=1");
    CHECK_STR(strtok_r(NULL, ";", &save), "y=2");
    char *d = strdup("copy");
    CHECK_STR(d, "copy");
    free(d);
    d = strndup("truncate", 5);
    CHECK_STR(d, "trunc");
    free(d);

    /* memory */
    char m[16];
    memset(m, 'x', sizeof m);
    CHECK(m[0] == 'x' && m[15] == 'x');
    memcpy(m, "12345", 5);
    CHECK(memcmp(m, "12345xxx", 8) == 0);
    memmove(m + 1, m, 5); /* overlapping, forwards */
    CHECK(memcmp(m, "112345xx", 8) == 0);
    memmove(m, m + 2, 4); /* overlapping, backwards */
    CHECK(memcmp(m, "2345", 4) == 0);
    CHECK(memchr(m, '4', 8) == m + 2);
    CHECK(memchr(m, 'q', 8) == NULL);
    CHECK(memcmp("a\0b", "a\0c", 3) < 0);
    int ints[4] = { 1, 2, 3, 4 };
    memset(ints, 0, sizeof ints);
    CHECK(ints[3] == 0);
    char big1[1000], big2[1000];
    for (int i = 0; i < 1000; i++) {
        big1[i] = (char)i;
    }
    memcpy(big2, big1, 1000);
    CHECK(memcmp(big1, big2, 1000) == 0);
    CHECK_STR(strerror(2), "No such file or directory");

    /* ctype */
    CHECK(isdigit('7') && !isdigit('a'));
    CHECK(isalpha('Q') && !isalpha('1'));
    CHECK(isalnum('z') && isalnum('5') && !isalnum('-'));
    CHECK(isspace(' ') && isspace('\t') && isspace('\n') && !isspace('x'));
    CHECK(isupper('A') && !isupper('a') && islower('a'));
    CHECK(isxdigit('f') && isxdigit('F') && !isxdigit('g'));
    CHECK(ispunct('!') && !ispunct('a') && !ispunct(' '));
    CHECK(isprint(' ') && !isprint('\n') && isgraph('!') && !isgraph(' '));
    CHECK(iscntrl('\n') && !iscntrl('a'));
    CHECK(toupper('a') == 'A' && tolower('Z') == 'z' && toupper('1') == '1');
    char word[] = "MiXeD 42";
    for (char *p = word; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
    CHECK_STR(word, "mixed 42");
    return done("string");
}
