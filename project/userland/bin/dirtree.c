/* dirtree [dir]: a directory and everything below it. */
#include <nyrf.h>

static long files, dirs;

static void walk(const char *path, const char *prefix, int depth)
{
    dirent_t e, next;
    if (depth > 16 || readdir(path, 0, &e) <= 0) {
        return;
    }
    for (uint64_t i = 0;; i++) {
        const int more = readdir(path, i + 1, &next) > 0;
        printf("%s%s %s%s\x1b[0m\n", prefix, more ? "\xe2\x94\x9c\xe2\x94\x80\xe2\x94\x80" : "\xe2\x94\x94\xe2\x94\x80\xe2\x94\x80",
               e.type == 2 ? "\x1b[1;34m" : "", e.name);
        if (e.type == 2) {
            dirs++;
            char sub[512], pre[256];
            snprintf(sub, sizeof(sub), "%s/%s", strcmp(path, "/") == 0 ? "" : path, e.name);
            snprintf(pre, sizeof(pre), "%s%s", prefix, more ? "\xe2\x94\x82   " : "    ");
            walk(sub, pre, depth + 1);
        } else {
            files++;
        }
        if (!more) {
            break;
        }
        e = next;
    }
}

int main(int argc, char **argv)
{
    char start[256];
    if (argc > 1) {
        strncpy(start, argv[1], sizeof(start) - 1);
        start[sizeof(start) - 1] = '\0';
    } else {
        getcwd(start, sizeof(start));
    }
    printf("\x1b[1;34m%s\x1b[0m\n", start);
    walk(start, "", 0);
    printf("\n%ld directories, %ld files\n", dirs, files);
    return 0;
}
