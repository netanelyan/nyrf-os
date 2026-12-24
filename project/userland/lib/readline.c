/* Line editing for readline() on the terminal: the kernel's own line input
 * (SYS_READ on fd 0) echoes and takes Backspace, and nothing more. Here the
 * keys come one at a time (getkey) and the program draws the line itself:
 *
 *   Left, Right, Home, End (and Ctrl+A, Ctrl+E)   move in the line
 *   Backspace, Delete                             take out a character
 *   Ctrl+U, Ctrl+K, Ctrl+W                        the line before the cursor,
 *                                                 after it, the word before it
 *   Up, Down                                      earlier lines, this program's
 *   Tab                                           four spaces (Python's indent)
 *   Enter; Ctrl+D on an empty line               the line; the end
 *
 * Drawing only ever goes from the cursor rightwards and back, with the
 * terminal's cursor escapes, so it needs to know nothing about the prompt
 * the program wrote before it. Lines are UTF-8; the cursor moves by whole
 * characters, each one column wide. */

#include <nyrf.h>

#define HIST_MAX 100

static char *hist[HIST_MAX];
static int   nhist;

static void out(const char *s, size_t n)
{
    if (n > 0) {
        write(1, s, n);
    }
}

static void left(int n)
{
    char e[16];
    if (n > 0) {
        out(e, (size_t)snprintf(e, sizeof(e), "\x1b[%dD", n));
    }
}

static void right(int n)
{
    char e[16];
    if (n > 0) {
        out(e, (size_t)snprintf(e, sizeof(e), "\x1b[%dC", n));
    }
}

static int is_cont(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

static int chars(const char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        k += !is_cont(s[i]);
    }
    return k;
}

/* The text from pos to the end drawn again, the rest of the row cleared,
 * the cursor put back at pos. */
static void redraw_tail(const char *b, int pos, int len)
{
    out(b + pos, (size_t)(len - pos));
    out("\x1b[K", 3);
    left(chars(b + pos, len - pos));
}

/* The whole line replaced by s, the cursor at its end. */
static int replace(char *b, size_t cap, int *pos, const char *s)
{
    left(chars(b, *pos));
    int n = (int)strlen(s);
    n     = n < (int)cap - 1 ? n : (int)cap - 1;
    memcpy(b, s, (size_t)n);
    out(b, (size_t)n);
    out("\x1b[K", 3);
    *pos = n;
    return n;
}

static void remember(const char *b, int len)
{
    if (len == 0 || (nhist > 0 && strcmp(hist[nhist - 1], b) == 0)) {
        return;
    }
    char *c = malloc((size_t)len + 1);
    if (c == NULL) {
        return;
    }
    memcpy(c, b, (size_t)len + 1);
    if (nhist == HIST_MAX) {
        free(hist[0]);
        memmove(hist, hist + 1, sizeof(hist[0]) * (HIST_MAX - 1));
        nhist--;
    }
    hist[nhist++] = c;
}

int readline_edit(char *b, size_t cap)
{
    int   len = 0, pos = 0;
    int   at    = nhist; /* the history entry shown; nhist is the line being written */
    char *draft = NULL;
    b[0]        = '\0';
    for (;;) {
        const int k = getkey(1000);
        if (k == 0) {
            continue;
        }
        if (k < 0) {
            free(draft);
            return -1; /* Ctrl+C: the program is ending */
        }
        if (k == '\n' || k == '\r') {
            out("\n", 1);
            b[len] = '\0';
            remember(b, len);
            free(draft);
            return len;
        }
        if (k == 0x04) { /* Ctrl+D */
            if (len == 0) {
                free(draft);
                return -1;
            }
            if (pos < len) {
                int e = pos + 1;
                while (e < len && is_cont(b[e])) {
                    e++;
                }
                memmove(b + pos, b + e, (size_t)(len - e));
                len -= e - pos;
                redraw_tail(b, pos, len);
            }
            continue;
        }
        switch (k) {
        case '\b':
        case 0x7F:
            if (pos > 0) {
                int s = pos - 1;
                while (s > 0 && is_cont(b[s])) {
                    s--;
                }
                memmove(b + s, b + pos, (size_t)(len - pos));
                len -= pos - s;
                pos = s;
                left(1);
                redraw_tail(b, pos, len);
            }
            continue;
        case KEY_DELETE:
            if (pos < len) {
                int e = pos + 1;
                while (e < len && is_cont(b[e])) {
                    e++;
                }
                memmove(b + pos, b + e, (size_t)(len - e));
                len -= e - pos;
                redraw_tail(b, pos, len);
            }
            continue;
        case KEY_LEFT:
            if (pos > 0) {
                pos--;
                while (pos > 0 && is_cont(b[pos])) {
                    pos--;
                }
                left(1);
            }
            continue;
        case KEY_RIGHT:
            if (pos < len) {
                pos++;
                while (pos < len && is_cont(b[pos])) {
                    pos++;
                }
                right(1);
            }
            continue;
        case KEY_HOME:
        case 0x01:
            left(chars(b, pos));
            pos = 0;
            continue;
        case KEY_END:
        case 0x05:
            right(chars(b + pos, len - pos));
            pos = len;
            continue;
        case 0x0B: /* Ctrl+K */
            len = pos;
            out("\x1b[K", 3);
            continue;
        case 0x15: /* Ctrl+U */
            left(chars(b, pos));
            memmove(b, b + pos, (size_t)(len - pos));
            len -= pos;
            pos = 0;
            redraw_tail(b, 0, len);
            continue;
        case 0x17: { /* Ctrl+W */
            int s = pos;
            while (s > 0 && b[s - 1] == ' ') {
                s--;
            }
            while (s > 0 && b[s - 1] != ' ') {
                s--;
            }
            left(chars(b + s, pos - s));
            memmove(b + s, b + pos, (size_t)(len - pos));
            len -= pos - s;
            pos = s;
            redraw_tail(b, pos, len);
            continue;
        }
        case KEY_UP:
        case KEY_DOWN: {
            const int to = k == KEY_UP ? at - 1 : at + 1;
            if (to < 0 || to > nhist) {
                continue;
            }
            if (at == nhist) {
                b[len] = '\0';
                free(draft);
                draft = malloc((size_t)len + 1);
                if (draft != NULL) {
                    memcpy(draft, b, (size_t)len + 1);
                }
            }
            at  = to;
            len = replace(b, cap, &pos, at == nhist ? (draft != NULL ? draft : "") : hist[at]);
            continue;
        }
        default: break;
        }
        char enc[4];
        int  n = 0;
        if (k == '\t') {
            memcpy(enc, "    ", 4);
            n = 4;
        } else if (k >= 0x20 && k < 0x7F) {
            enc[0] = (char)k;
            n      = 1;
        } else if (k >= 0xA0 && k < 0x100) {
            enc[0] = (char)(0xC0 | (k >> 6));
            enc[1] = (char)(0x80 | (k & 0x3F));
            n      = 2;
        }
        if (n == 0 || len + n >= (int)cap) {
            continue;
        }
        memmove(b + pos + n, b + pos, (size_t)(len - pos));
        memcpy(b + pos, enc, (size_t)n);
        len += n;
        out(b + pos, (size_t)(len - pos));
        pos += n;
        left(chars(b + pos, len - pos));
    }
}
