/* JSON, read where it lies. See include/kernel/json.h.
 *
 * Every lookup walks the text from the value it starts at: skipping a value
 * is the one operation, and finding a key or an index is skipping the ones
 * before it. Fine for documents of kilobytes, which is what services answer
 * with. Malformed text makes a lookup fail, never read past the end. */

#include <kernel/json.h>
#include <kernel/string.h>

static const char *ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

/* Past the value at p: NULL if there is none. */
static const char *skip(const char *p, const char *e, int depth)
{
    p = ws(p, e);
    if (p >= e || depth > 64) {
        return NULL;
    }
    if (*p == '"') {
        for (p++; p < e; p++) {
            if (*p == '\\') {
                p++;
            } else if (*p == '"') {
                return p + 1;
            }
        }
        return NULL;
    }
    if (*p == '{' || *p == '[') {
        const char close = *p == '{' ? '}' : ']';
        p                = ws(p + 1, e);
        if (p < e && *p == close) {
            return p + 1;
        }
        for (;;) {
            if (close == '}') {
                p = skip(p, e, depth + 1); /* the key */
                p = p != NULL ? ws(p, e) : NULL;
                if (p == NULL || p >= e || *p != ':') {
                    return NULL;
                }
                p++;
            }
            p = skip(p, e, depth + 1);
            p = p != NULL ? ws(p, e) : NULL;
            if (p == NULL || p >= e) {
                return NULL;
            }
            if (*p == close) {
                return p + 1;
            }
            if (*p != ',') {
                return NULL;
            }
            p++;
        }
    }
    /* A number, true, false or null: up to what ends it. */
    const char *s = p;
    while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') {
        p++;
    }
    return p > s ? p : NULL;
}

json_t json_doc(const char *text, size_t len)
{
    const json_t d = { text, len };
    return d;
}

/* One step: a key of an object, or an index of an array. */
static int step(json_t v, const char *key, size_t kn, json_t *out)
{
    const char *p = ws(v.p, v.p + v.n), *e = v.p + v.n;
    if (p >= e) {
        return 0;
    }
    int index = -1;
    if (kn > 0 && key[0] >= '0' && key[0] <= '9') {
        index = 0;
        for (size_t i = 0; i < kn; i++) {
            index = index * 10 + (key[i] - '0');
        }
    }
    if (*p == '[' && index >= 0) {
        p = ws(p + 1, e);
        for (int i = 0; p < e && *p != ']'; i++) {
            const char *end = skip(p, e, 0);
            if (end == NULL) {
                return 0;
            }
            if (i == index) {
                out->p = p, out->n = (size_t)(end - p);
                return 1;
            }
            p = ws(end, e);
            if (p < e && *p == ',') {
                p = ws(p + 1, e);
            }
        }
        return 0;
    }
    if (*p != '{') {
        return 0;
    }
    p = ws(p + 1, e);
    while (p < e && *p == '"') {
        const char *ks = p + 1, *ke = skip(p, e, 0);
        if (ke == NULL) {
            return 0;
        }
        p = ws(ke, e);
        if (p >= e || *p != ':') {
            return 0;
        }
        p                 = ws(p + 1, e);
        const char *end   = skip(p, e, 0);
        const size_t klen = (size_t)(ke - 1 - ks);
        if (end == NULL) {
            return 0;
        }
        if (klen == kn && memcmp(ks, key, kn) == 0) {
            out->p = p, out->n = (size_t)(end - p);
            return 1;
        }
        p = ws(end, e);
        if (p < e && *p == ',') {
            p = ws(p + 1, e);
        }
    }
    return 0;
}

int json_get(json_t v, const char *path, json_t *out)
{
    json_t cur = v;
    while (*path != '\0') {
        const char *dot = strchr(path, '.');
        const size_t n  = dot != NULL ? (size_t)(dot - path) : strlen(path);
        if (!step(cur, path, n, &cur)) {
            return 0;
        }
        path += n + (dot != NULL);
    }
    *out = cur;
    return 1;
}

int json_count(json_t a)
{
    const char *p = ws(a.p, a.p + a.n), *e = a.p + a.n;
    if (p >= e || *p != '[') {
        return -1;
    }
    p = ws(p + 1, e);
    int n = 0;
    while (p < e && *p != ']') {
        const char *end = skip(p, e, 0);
        if (end == NULL) {
            return n;
        }
        n++;
        p = ws(end, e);
        if (p < e && *p == ',') {
            p = ws(p + 1, e);
        }
    }
    return n;
}

int json_num100(json_t v, int64_t *out)
{
    const char *p = ws(v.p, v.p + v.n), *e = v.p + v.n;
    int         neg = 0;
    if (p < e && *p == '-') {
        neg = 1, p++;
    }
    if (p >= e || *p < '0' || *p > '9') {
        return 0;
    }
    int64_t whole = 0;
    while (p < e && *p >= '0' && *p <= '9') {
        whole = whole * 10 + (*p++ - '0');
    }
    int64_t frac = 0;
    if (p < e && *p == '.') {
        p++;
        /* Two places, rounded on the third. */
        int digits = 0, third = 0;
        while (p < e && *p >= '0' && *p <= '9') {
            if (digits < 2) {
                frac = frac * 10 + (*p - '0');
            } else if (digits == 2) {
                third = *p - '0';
            }
            digits++, p++;
        }
        while (digits < 2) {
            frac *= 10, digits++;
        }
        frac += third >= 5;
    }
    const int64_t x = whole * 100 + frac;
    *out            = neg ? -x : x;
    return 1;
}

int json_str(json_t v, char *out, size_t cap)
{
    const char *p = ws(v.p, v.p + v.n), *e = v.p + v.n;
    if (p >= e || *p != '"' || cap == 0) {
        return 0;
    }
    size_t o = 0;
    for (p++; p < e && *p != '"' && o + 4 < cap; p++) {
        if (*p != '\\') {
            out[o++] = *p;
            continue;
        }
        if (++p >= e) {
            break;
        }
        switch (*p) {
        case 'n': out[o++] = '\n'; break;
        case 't': out[o++] = '\t'; break;
        case 'r': out[o++] = '\r'; break;
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case 'u': {
            /* \uXXXX, as UTF-8; pairs of surrogates are not joined. */
            unsigned cp = 0;
            for (int i = 1; i <= 4 && p + i < e; i++) {
                const char ch = p[i];
                cp = cp * 16 + (unsigned)(ch >= '0' && ch <= '9' ? ch - '0' : (ch | 0x20) >= 'a' && (ch | 0x20) <= 'f' ? (ch | 0x20) - 'a' + 10 : 0);
            }
            p += 4;
            if (cp < 0x80) {
                out[o++] = (char)cp;
            } else if (cp < 0x800) {
                out[o++] = (char)(0xC0 | cp >> 6), out[o++] = (char)(0x80 | (cp & 63));
            } else {
                out[o++] = (char)(0xE0 | cp >> 12), out[o++] = (char)(0x80 | (cp >> 6 & 63)), out[o++] = (char)(0x80 | (cp & 63));
            }
            break;
        }
        default: out[o++] = *p; break;
        }
    }
    out[o] = '\0';
    return 1;
}
