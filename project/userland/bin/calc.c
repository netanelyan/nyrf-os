/* calc: arithmetic on doubles, with the usual functions.
 *
 *   calc 2*pi*sqrt(2)          once, from the arguments
 *   calc                       a line at a time, until Ctrl+D
 *
 * + - * / % and ^ (power, right to left), brackets, unary minus; sin cos tan
 * asin acos atan sinh cosh tanh sqrt exp ln log (base 10) log2 abs floor
 * ceil round; pi, e, and ans for the last answer. Parsed by recursive
 * descent: expr is terms added, term is powers multiplied, power is a unary
 * raised to a power. */

#include <nyrf.h>

static const char *p;
static const char *error, *where;
static double      ans;

static void fail(const char *why)
{
    if (error == NULL) {
        error = why;
        where = p; /* the first, where it went wrong: what follows is not looked at */
    }
}

static void skip(void)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
}

static int is_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static double expr(void);

static double call(const char *name, double x)
{
    static const struct {
        const char *name;
        double (*f)(double);
    } fns[] = {
        { "sin", sin },   { "cos", cos },   { "tan", tan },     { "asin", asin },   { "acos", acos },
        { "atan", atan }, { "sinh", sinh }, { "cosh", cosh },   { "tanh", tanh },   { "sqrt", sqrt },
        { "exp", exp },   { "ln", log },    { "log", log10 },   { "log2", log2 },   { "abs", fabs },
        { "floor", floor }, { "ceil", ceil }, { "round", round },
    };
    for (unsigned i = 0; i < sizeof(fns) / sizeof(fns[0]); i++) {
        if (strcmp(fns[i].name, name) == 0) {
            return fns[i].f(x);
        }
    }
    fail("no such function");
    return 0;
}

static double primary(void)
{
    skip();
    if (*p == '(') {
        p++;
        const double v = expr();
        skip();
        if (*p != ')') {
            fail("a ) is missing");
            return 0;
        }
        p++;
        return v;
    }
    if ((*p >= '0' && *p <= '9') || *p == '.') {
        char        *end;
        const double v = strtod(p, &end);
        p              = end;
        return v;
    }
    if (is_alpha(*p)) {
        char name[16];
        int  n = 0;
        while ((is_alpha(*p) || (*p >= '0' && *p <= '9')) && n < 15) {
            name[n++] = *p++;
        }
        name[n] = '\0';
        skip();
        if (*p == '(') {
            p++;
            const double v = expr();
            skip();
            if (*p != ')') {
                fail("a ) is missing");
                return 0;
            }
            p++;
            return call(name, v);
        }
        if (strcmp(name, "pi") == 0) {
            return M_PI;
        }
        if (strcmp(name, "e") == 0) {
            return M_E;
        }
        if (strcmp(name, "ans") == 0) {
            return ans;
        }
        fail("no such name");
        return 0;
    }
    fail(*p == '\0' ? "it ends too soon" : "something unexpected");
    return 0;
}

static double unary(void)
{
    skip();
    if (*p == '-') {
        p++;
        return -unary();
    }
    if (*p == '+') {
        p++;
        return unary();
    }
    return primary();
}

static double power(void)
{
    const double base = unary();
    skip();
    if (*p == '^') {
        p++;
        return pow(base, power()); /* right to left: 2^3^2 is 2^9 */
    }
    return base;
}

static double term(void)
{
    double v = power();
    for (;;) {
        skip();
        if (*p == '*') {
            p++, v *= power();
        } else if (*p == '/') {
            p++, v /= power();
        } else if (*p == '%') {
            p++, v = fmod(v, power());
        } else {
            return v;
        }
    }
}

static double expr(void)
{
    double v = term();
    for (;;) {
        skip();
        if (*p == '+') {
            p++, v += term();
        } else if (*p == '-') {
            p++, v -= term();
        } else {
            return v;
        }
    }
}

static int evaluate(const char *line)
{
    p     = line;
    error = NULL;
    skip();
    if (*p == '\0') {
        return 0;
    }
    const double v = expr();
    skip();
    if (*p != '\0') {
        fail("something unexpected");
    }
    if (error != NULL) {
        if (*where == '\0') {
            printf("\x1b[31mcalc: %s, at the end\x1b[0m\n", error);
        } else {
            printf("\x1b[31mcalc: %s, at \"%s\"\x1b[0m\n", error, where);
        }
        return 1;
    }
    ans = v;
    printf("%.15g\n", v);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        /* The arguments together, as one expression: calc 1 + 2 works too. */
        char   line[512];
        size_t n = 0;
        for (int i = 1; i < argc && n + 2 < sizeof(line); i++) {
            n += (size_t)snprintf(line + n, sizeof(line) - n, "%s%s", i > 1 ? " " : "", argv[i]);
        }
        return evaluate(line);
    }
    /* A person gets a prompt; a pipe or a file, only the answers. */
    const int person = isatty(0);
    if (person) {
        printf("calc: an expression a line, Ctrl+D to end. ans is the last answer.\n");
    }
    char line[512];
    int  status = 0;
    for (;;) {
        if (person) {
            printf("\x1b[36m=\x1b[0m ");
        }
        if (readline(line, sizeof(line)) < 0) {
            if (person) {
                printf("\n");
            }
            return status;
        }
        status |= evaluate(line);
    }
}
