/* kvsnprintf. See include/kernel/fmt.h for the supported subset. */

#include <kernel/fmt.h>

#include <stdint.h>

/* An output cursor that counts every character but stores only those that
 * fit, which is what gives snprintf its "length it would have had" result. */
typedef struct {
    char  *buf;
    size_t size;
    size_t len;
} out_t;

static void put(out_t *o, char c)
{
    if (o->len + 1 < o->size) {
        o->buf[o->len] = c;
    }
    o->len++;
}

static void pad(out_t *o, char c, int n)
{
    while (n-- > 0) {
        put(o, c);
    }
}

/* Digits of v in `base`, into tmp backwards; returns how many. 22 bytes holds
 * 2^64 in octal, more than any base used here needs. */
static int to_digits(char tmp[22], uint64_t v, unsigned base, int upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int         n      = 0;

    do {
        tmp[n++] = digits[v % base];
        v /= base;
    } while (v != 0);
    return n;
}

/* sign is '-', '+' or 0 for none. */
static void put_number(out_t *o, uint64_t v, char sign, unsigned base, int upper,
                       int width, int left, int zero)
{
    char tmp[22];
    int  n     = to_digits(tmp, v, base, upper);
    int  total = n + (sign ? 1 : 0);

    if (left) {
        if (sign) {
            put(o, sign);
        }
        while (n > 0) {
            put(o, tmp[--n]);
        }
        pad(o, ' ', width - total);
        return;
    }

    if (zero) {
        /* The sign goes before the zeros: -0042, not 00-42. */
        if (sign) {
            put(o, sign);
        }
        pad(o, '0', width - total);
    } else {
        pad(o, ' ', width - total);
        if (sign) {
            put(o, sign);
        }
    }
    while (n > 0) {
        put(o, tmp[--n]);
    }
}

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    out_t o = { .buf = buf, .size = size, .len = 0 };

    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p != '%') {
            put(&o, *p);
            continue;
        }
        p++;

        int left = 0, zero = 0, plus = 0;
        for (;; p++) {
            if (*p == '-') {
                left = 1;
            } else if (*p == '+') {
                plus = 1;
            } else if (*p == '0') {
                zero = 1;
            } else {
                break;
            }
        }

        int width = 0;
        if (*p == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                left  = 1;
                width = -width;
            }
            p++;
        } else {
            while (*p >= '0' && *p <= '9') {
                width = width * 10 + (*p++ - '0');
            }
        }

        int precision = -1;
        if (*p == '.') {
            p++;
            precision = 0;
            if (*p == '*') {
                precision = va_arg(ap, int);
                precision = precision < 0 ? -1 : precision;
                p++;
            } else {
                while (*p >= '0' && *p <= '9') {
                    precision = precision * 10 + (*p++ - '0');
                }
            }
        }

        /* 0 = int, 1 = long, 2 = long long, 3 = size_t. All but int are 64
         * bits on this target, which the va_arg calls below rely on. */
        int length = 0;
        if (*p == 'l') {
            length = 1;
            p++;
            if (*p == 'l') {
                length = 2;
                p++;
            }
        } else if (*p == 'z') {
            length = 3;
            p++;
        }

        switch (*p) {
        case 'd':
        case 'i': {
            int64_t v = length ? va_arg(ap, int64_t) : va_arg(ap, int);
            /* Negate in unsigned arithmetic: -INT64_MIN does not exist as a
             * signed value, but its unsigned magnitude does. */
            uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
            put_number(&o, mag, v < 0 ? '-' : (plus ? '+' : 0), 10, 0, width, left, zero);
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            uint64_t v = length ? va_arg(ap, uint64_t) : va_arg(ap, unsigned int);
            put_number(&o, v, 0, *p == 'u' ? 10 : 16, *p == 'X', width, left, zero);
            break;
        }
        case 'p': {
            uint64_t v = (uint64_t)(uintptr_t)va_arg(ap, void *);
            put(&o, '0');
            put(&o, 'x');
            put_number(&o, v, 0, 16, 0, 16, 0, 1);
            break;
        }
        case 'c': {
            /* char is promoted to int through varargs. */
            char c = (char)va_arg(ap, int);
            if (!left) {
                pad(&o, ' ', width - 1);
            }
            put(&o, c);
            if (left) {
                pad(&o, ' ', width - 1);
            }
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (s == NULL) {
                s = "(null)";
            }
            int n = 0;
            while (s[n] != '\0' && (precision < 0 || n < precision)) {
                n++;
            }
            if (!left) {
                pad(&o, ' ', width - n);
            }
            for (int i = 0; i < n; i++) {
                put(&o, s[i]);
            }
            if (left) {
                pad(&o, ' ', width - n);
            }
            break;
        }
        case '%':
            put(&o, '%');
            break;
        case '\0':
            /* A lone '%' at the very end. Stop rather than read past it. */
            p--;
            break;
        default:
            /* Unknown: echo it, so the mistake is visible in the output. */
            put(&o, '%');
            put(&o, *p);
            break;
        }
    }

    if (size != 0) {
        o.buf[o.len < size ? o.len : size - 1] = '\0';
    }
    return (int)o.len;
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
