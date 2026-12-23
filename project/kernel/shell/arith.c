/* $(( ... )): integer arithmetic, as in sh. 64-bit signed, C's operators and
 * precedence plus ** for powers, numbers in decimal or 0x hex, and variable
 * names standing for their values. A precedence-climbing parser: one
 * function for operands, one loop for every binary operator. */

#include <kernel/nysh.h>
#include <kernel/string.h>

typedef struct {
    const char *p;
    const char *err;
} ax_t;

typedef struct {
    const char *op;
    int         prec;
} binop_t;

/* Longer spellings first, so "<=" is not read as "<" then "=". */
static const binop_t binops[] = {
    { "**", 12 }, { "||", 1 }, { "&&", 2 }, { "==", 6 }, { "!=", 6 }, { "<=", 7 }, { ">=", 7 },
    { "<<", 8 },  { ">>", 8 }, { "|", 3 },  { "^", 4 },  { "&", 5 },  { "<", 7 },  { ">", 7 },
    { "+", 9 },   { "-", 9 },  { "*", 10 }, { "/", 10 }, { "%", 10 },
};

static void skip_space(ax_t *a)
{
    while (*a->p == ' ' || *a->p == '\t') {
        a->p++;
    }
}

static int is_name(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '?';
}

static int64_t parse_number(const char *s, const char **end)
{
    int64_t v = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        for (;; s++) {
            const char c = *s;
            const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) {
                break;
            }
            v = v * 16 + d;
        }
    } else {
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s++ - '0');
        }
    }
    *end = s;
    return v;
}

static int64_t binary(ax_t *a, int min_prec);

static int64_t operand(ax_t *a)
{
    skip_space(a);
    const char c = *a->p;
    if (c == '-' || c == '+' || c == '!' || c == '~') {
        a->p++;
        const int64_t v = operand(a);
        return c == '-' ? -v : c == '+' ? v : c == '!' ? !v : ~v;
    }
    if (c == '(') {
        a->p++;
        const int64_t v = binary(a, 1);
        skip_space(a);
        if (*a->p != ')') {
            a->err = "a ( is not closed";
            return 0;
        }
        a->p++;
        return v;
    }
    if (c >= '0' && c <= '9') {
        return parse_number(a->p, &a->p);
    }
    if (is_name(c)) {
        char name[32];
        int  n = 0;
        while ((is_name(*a->p) || (*a->p >= '0' && *a->p <= '9')) && n < (int)sizeof(name) - 1) {
            name[n++] = *a->p++;
        }
        name[n] = '\0';
        char value[64];
        if (!var_get(name, value, sizeof(value))) {
            return 0; /* unset is 0, as in sh */
        }
        const char *v   = value;
        int         neg = *v == '-';
        v += neg;
        const char   *end;
        const int64_t x = parse_number(v, &end);
        return neg ? -x : x;
    }
    a->err = c == '\0' ? "the expression ends too soon" : "something that is not a number";
    return 0;
}

static int64_t apply(ax_t *a, const char *op, int64_t l, int64_t r)
{
    switch (op[0]) {
    case '+': return l + r;
    case '-': return l - r;
    case '*':
        if (op[1] == '*') {
            if (r < 0) {
                a->err = "a negative power";
                return 0;
            }
            int64_t v = 1;
            for (int64_t i = 0; i < r && i < 64; i++) {
                v *= l;
            }
            return v;
        }
        return l * r;
    case '/':
    case '%':
        if (r == 0) {
            a->err = "division by zero";
            return 0;
        }
        return op[0] == '/' ? l / r : l % r;
    case '<':
        return op[1] == '<' ? (int64_t)((uint64_t)l << (r & 63)) : op[1] == '=' ? l <= r : l < r;
    case '>':
        return op[1] == '>' ? l >> (r & 63) : op[1] == '=' ? l >= r : l > r;
    case '=': return l == r;
    case '!': return l != r;
    case '&': return op[1] == '&' ? (l && r) : (l & r);
    case '|': return op[1] == '|' ? (l || r) : (l | r);
    case '^': return l ^ r;
    default:  return 0;
    }
}

static int64_t binary(ax_t *a, int min_prec)
{
    int64_t lhs = operand(a);
    while (a->err == NULL) {
        skip_space(a);
        const binop_t *op = NULL;
        for (unsigned i = 0; i < sizeof(binops) / sizeof(binops[0]); i++) {
            if (strncmp(a->p, binops[i].op, strlen(binops[i].op)) == 0) {
                op = &binops[i];
                break;
            }
        }
        if (op == NULL || op->prec < min_prec) {
            break;
        }
        a->p += strlen(op->op);
        /* ** groups to the right, everything else to the left. */
        const int64_t rhs = binary(a, op->prec == 12 ? op->prec : op->prec + 1);
        lhs               = apply(a, op->op, lhs, rhs);
    }
    return lhs;
}

const char *nysh_arith(const char *expr, int64_t *out)
{
    ax_t a = { .p = expr, .err = NULL };
    *out   = binary(&a, 1);
    skip_space(&a);
    if (a.err == NULL && *a.p != '\0') {
        a.err = "something after the end of the expression";
    }
    return a.err;
}
