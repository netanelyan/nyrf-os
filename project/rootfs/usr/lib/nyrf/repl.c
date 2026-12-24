/* repl.c: what the C shell's programs have beside the C library (see
 * userland/bin/c.c).
 *
 * Each entry typed into c is a program of its own, and its variables
 * must still be there for the next. So c links every program the same
 * way: the globals, the strings and the heap at addresses that do not
 * change from one entry to the next (cc's persistent layout). Then the
 * memory is the state: __repl_begin reads the last entry's back from a
 * file - the data region as far as it reached, then the heap - and
 * __repl_end, at exit, writes this one's. A pointer kept in a variable
 * still points where it did. What does not carry over is outside the
 * memory: open files, and the code's own addresses when a function is
 * redefined.
 *
 * The rest prints values for the entry's last expression: (int) 42,
 * (double) 0.1, (char *) "text", a struct member by member. */

#include <nyrf.h>

typedef struct {
    char     magic[8];
    uint64_t data_len, heap_len;
} __repl_header;

static const char *state_path;
static long        region_base, region_used, heap_base;
static int         plain; /* c -e: the value alone, for pipes */
extern void (*__repl_save_hook)(void);

static void save_state(void)
{
    fflush(NULL);
    fflush(stdin);
    if (state_path == NULL) {
        return;
    }
    const int fd = open(state_path, O_WRITE);
    if (fd < 0) {
        return;
    }
    char         *top = sbrk(0);
    __repl_header h;
    memcpy(h.magic, "NYRFREPL", 8);
    h.data_len = (uint64_t)region_used;
    h.heap_len = (uint64_t)(top - (char *)heap_base);
    write(fd, &h, sizeof(h));
    /* the data as it is - with this hook already cleared, so the next entry sets its own */
    write(fd, (void *)region_base, (size_t)h.data_len);
    write(fd, (void *)heap_base, (size_t)h.heap_len);
    close(fd);
}

void __repl_begin(long base, long used, long heap, const char *path, int plain_values)
{
    const int fd = path != NULL ? open(path, O_READ) : -1;
    if (fd >= 0) {
        __repl_header h;
        if (read(fd, &h, sizeof(h)) == (long)sizeof(h) && memcmp(h.magic, "NYRFREPL", 8) == 0 &&
            (long)h.data_len <= used && (char *)sbrk(0) == (char *)heap) {
            /* the region as the last entry left it: what is past it is new, as linked */
            char *at = (char *)base;
            long  n  = (long)h.data_len;
            while (n > 0) {
                const long r = read(fd, at, (size_t)n);
                if (r <= 0) {
                    break;
                }
                at += r, n -= r;
            }
            if (h.heap_len > 0 && sbrk((long)h.heap_len) == (void *)heap) {
                at = (char *)heap;
                n  = (long)h.heap_len;
                while (n > 0) {
                    const long r = read(fd, at, (size_t)n);
                    if (r <= 0) {
                        break;
                    }
                    at += r, n -= r;
                }
            }
        }
        close(fd);
    }
    /* set after the restore, which brought back the last entry's own */
    region_base      = base;
    region_used      = used;
    heap_base        = heap;
    plain            = plain_values;
    state_path       = path;
    __repl_save_hook = save_state;
}

/* -- the printers -- */

static int colour_out(void)
{
    return !plain && isatty(1);
}

static void show_type(const char *type)
{
    if (plain) {
        return;
    }
    if (colour_out()) {
        printf("\x1b[2m(%s)\x1b[0m ", type);
    } else {
        printf("(%s) ", type);
    }
}

void __repl_show_int(const char *type, long v)
{
    show_type(type);
    printf("%ld\n", v);
}

void __repl_show_uint(const char *type, long v)
{
    show_type(type);
    if ((unsigned long)v > 0xFFFF && !plain) {
        printf("%lu (0x%lx)\n", (unsigned long)v, (unsigned long)v);
    } else {
        printf("%lu\n", (unsigned long)v);
    }
}

void __repl_show_bool(const char *type, long v)
{
    show_type(type);
    printf("%s\n", v ? "true" : "false");
}

static void put_char_lit(int c)
{
    switch (c) {
    case '\n': printf("\\n"); return;
    case '\t': printf("\\t"); return;
    case '\r': printf("\\r"); return;
    case '\0': printf("\\0"); return;
    case '\\': printf("\\\\"); return;
    case '\'': printf("\\'"); return;
    case '"': printf("\\\""); return;
    default:
        if (c >= 32 && c < 127) {
            putchar(c);
        } else {
            printf("\\x%02x", c & 0xFF);
        }
    }
}

void __repl_show_char(const char *type, long v)
{
    show_type(type);
    if (plain) {
        printf("%ld\n", v);
        return;
    }
    printf("%ld '", v);
    put_char_lit((int)v);
    printf("'\n");
}

/* The shortest digits that read back as the same double. */
static void put_double(double v, int max_digits)
{
    char buf[64];
    for (int p = 1; p <= max_digits; p++) {
        snprintf(buf, sizeof(buf), "%.*g", p, v);
        if ((max_digits == 9 ? (double)strtof(buf, NULL) : strtod(buf, NULL)) == v) {
            break;
        }
    }
    printf("%s", buf);
    /* a whole number still looks like a double */
    if (strchr(buf, '.') == NULL && strchr(buf, 'e') == NULL && strchr(buf, 'n') == NULL && strchr(buf, 'i') == NULL) {
        printf(".0");
    }
}

void __repl_show_double(const char *type, double v)
{
    show_type(type);
    put_double(v, 17);
    printf("\n");
}

void __repl_show_float(const char *type, double v)
{
    show_type(type);
    put_double(v, 9);
    printf("\n");
}

static void put_string(const char *s, int max)
{
    putchar('"');
    int n = 0;
    for (; *s && n < max; s++, n++) {
        put_char_lit((unsigned char)*s);
    }
    putchar('"');
    if (*s) {
        printf("...");
    }
}

void __repl_show_str(const char *type, const char *s)
{
    show_type(type);
    if (s == NULL) {
        printf("NULL\n");
        return;
    }
    if (plain) {
        printf("%s\n", s);
        return;
    }
    put_string(s, 200);
    printf("\n");
}

void __repl_show_ptr(const char *type, void *p)
{
    show_type(type);
    if (p == NULL) {
        printf("NULL\n");
    } else {
        printf("%p\n", p);
    }
}

static long load_int(const char *p, int size, int is_unsigned)
{
    switch (size) {
    case 1: return is_unsigned ? (long)*(const unsigned char *)p : (long)*(const signed char *)p;
    case 2: return is_unsigned ? (long)*(const unsigned short *)p : (long)*(const short *)p;
    case 4: return is_unsigned ? (long)*(const unsigned int *)p : (long)*(const int *)p;
    default: return *(const long *)p;
    }
}

static void put_value(const char *p, char kind, int size, int bitoff, int bitwidth)
{
    if (bitoff >= 0) {
        unsigned long u = (unsigned long)load_int(p, size, 1);
        u               = u >> bitoff;
        u &= bitwidth >= 64 ? ~0UL : (1UL << bitwidth) - 1;
        if (kind == 'i' && bitwidth < 64 && (u >> (bitwidth - 1)) & 1) {
            printf("%ld", (long)(u | ~((1UL << bitwidth) - 1)));
        } else {
            printf("%lu", u);
        }
        return;
    }
    switch (kind) {
    case 'i': printf("%ld", load_int(p, size, 0)); return;
    case 'u': printf("%lu", (unsigned long)load_int(p, size, 1)); return;
    case 'f': put_double(*(const float *)p, 9); return;
    case 'd': put_double(*(const double *)p, 17); return;
    case 'p': {
        void *v = *(void *const *)p;
        if (v == NULL) {
            printf("NULL");
        } else {
            printf("%p", v);
        }
        return;
    }
    case 's': {
        const char *s = *(const char *const *)p;
        if (s == NULL) {
            printf("NULL");
        } else {
            put_string(s, 40);
        }
        return;
    }
    default: printf("..."); return;
    }
}

/* A struct or an array: its bytes, and layout's lines of "name kind offset size count bitoff bitwidth". */
void __repl_show_mem(const char *type, void *mem, const char *layout)
{
    show_type(type);
    const char *base = mem;
    int         first = 1;
    if (strncmp(layout, "[] c ", 5) == 0) {
        /* a char array: as the string it holds */
        int count = 0;
        sscanf(layout + 5, "%*d %*d %d", &count);
        int n = 0;
        while (n < count && base[n] != '\0') {
            n++;
        }
        putchar('"');
        for (int i = 0; i < n && i < 200; i++) {
            put_char_lit((unsigned char)base[i]);
        }
        printf("\"\n");
        return;
    }
    printf("{ ");
    while (*layout) {
        char name[64];
        char kind;
        int  off, size, count, bitoff, bitwidth, used = 0;
        if (sscanf(layout, "%63s %c %d %d %d %d %d%n", name, &kind, &off, &size, &count, &bitoff, &bitwidth, &used) < 7) {
            break;
        }
        layout += used;
        while (*layout == '\n') {
            layout++;
        }
        if (!first) {
            printf(", ");
        }
        first = 0;
        if (strcmp(name, "[]") != 0) {
            printf(".%s = ", name);
        }
        if (kind == 'c' && count > 1) {
            /* a char array: as a string, as far as it goes */
            int n = 0;
            while (n < count && base[off + n] != '\0') {
                n++;
            }
            putchar('"');
            for (int i = 0; i < n && i < 60; i++) {
                put_char_lit((unsigned char)base[off + i]);
            }
            putchar('"');
            continue;
        }
        if (count != 1) {
            const int inner = strcmp(name, "[]") != 0;
            if (inner) {
                printf("{ ");
            }
            for (int i = 0; i < count; i++) {
                if (i == 16) {
                    printf(", ...");
                    break;
                }
                if (i > 0) {
                    printf(", ");
                }
                put_value(base + off + i * size, kind, size, -1, 0);
            }
            if (inner) {
                printf(" }");
            }
            continue;
        }
        put_value(base + off, kind, size, bitoff, bitwidth);
    }
    printf(" }\n");
}
