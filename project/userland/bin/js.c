/* js: JavaScript, on nyrf's own engine (kernel/js/, compiled in).
 *
 *   js file.js        runs a script, then its promise jobs and timers
 *   js -e 'code'      runs code, and prints what it comes to
 *   js                a prompt: each line run as it is typed, its value shown;
 *                     a line that ends part way through a statement waits for more
 *   js -t [dir]       the conformance tests (/usr/share/js-tests by default):
 *                     each NN-name.js's output against its NN-name.expected,
 *                     line by line, every line one assertion
 *
 * setTimeout and setInterval are this program's, not the engine's: a list
 * of timers by when they are due, run in that order once the script and
 * its microtasks are done. The tests run on a pretend clock that jumps
 * straight to the next timer, so they take no longer than their work.
 *
 * Built with JS_HOST defined, the same file runs on a desktop machine, on
 * its C library, to try the engine there quickly. */

#ifdef JS_HOST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/time.h>
#endif
#include <kernel/js.h>
#else
#include <nyrf.h>
#include <kernel/js.h>
#endif

/* -- the host ------------------------------------------------------------------------------------------ */

static char  *out_buf;   /* the tests: console output gathered here instead of printed */
static size_t out_len, out_cap;
static int    virtual_time;
static uint64_t vclock;  /* ms, for the tests */

static void *h_alloc(size_t n)
{
    return malloc(n);
}

static void h_free(void *p)
{
    free(p);
}

#ifdef JS_HOST
static uint64_t wall_ms(void)
{
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return t / 10000 - 11644473600000ull;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
#endif
}

static uint64_t mono_us_raw(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart * 1000000.0 / f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
#endif
}

static void sleep_for(uint64_t ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}
#else
static uint64_t boot_wall_ms, boot_mono_ms;

static uint64_t wall_ms(void)
{
    if (boot_wall_ms == 0) {
        boot_wall_ms = time() * 1000;
        boot_mono_ms = uptime_ns() / 1000000;
    }
    return boot_wall_ms + uptime_ns() / 1000000 - boot_mono_ms;
}

static uint64_t mono_us_raw(void)
{
    return uptime_ns() / 1000;
}

static void sleep_for(uint64_t ms)
{
    sleep_ms(ms);
}
#endif

static uint64_t h_now_ms(void)
{
    return virtual_time ? 1766534400000ull + vclock : wall_ms();
}

static uint64_t h_mono_us(void)
{
    return virtual_time ? vclock * 1000 : mono_us_raw();
}

static int tz_minutes_value;

static int h_tz(void)
{
    return virtual_time ? 0 : tz_minutes_value;
}

static void out_append(const char *s, size_t n)
{
    if (out_len + n + 1 > out_cap) {
        size_t cap = out_cap ? out_cap * 2 : 4096;
        while (cap < out_len + n + 1) {
            cap *= 2;
        }
        char *b = malloc(cap);
        if (b == NULL) {
            return;
        }
        if (out_buf != NULL) {
            memcpy(b, out_buf, out_len);
            free(out_buf);
        }
        out_buf = b;
        out_cap = cap;
    }
    memcpy(out_buf + out_len, s, n);
    out_len += n;
}

static void h_print(void *ctx, int level, const char *s, size_t n)
{
    (void)ctx;
    (void)level;
    if (out_buf != NULL || virtual_time) {
        out_append(s, n);
        out_append("\n", 1);
        return;
    }
#ifdef JS_HOST
    fwrite(s, 1, n, stdout);
    fputc('\n', stdout);
#else
    write(1, s, n);
    write(1, "\n", 1);
#endif
}

static uint32_t h_random(void)
{
    return (uint32_t)(mono_us_raw() * 2654435761u) ^ 0x9E3779B9u;
}

static void print_str(const char *s)
{
#ifdef JS_HOST
    fputs(s, stdout);
    fflush(stdout);
#else
    write(1, s, strlen(s));
#endif
}

/* -- files ------------------------------------------------------------------------------------------ */

static char *read_file(const char *path, size_t *len)
{
#ifdef JS_HOST
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b == NULL) {
        fclose(f);
        return NULL;
    }
    *len = fread(b, 1, (size_t)n, f);
    b[*len] = '\0';
    fclose(f);
    return b;
#else
    const int fd = open(path, O_READ);
    if (fd < 0) {
        return NULL;
    }
    size_t cap = 65536, n = 0;
    char  *b   = malloc(cap);
    for (;;) {
        if (b == NULL) {
            close(fd);
            return NULL;
        }
        if (n + 16384 + 1 > cap) {
            cap *= 2;
            b = realloc(b, cap);
            continue;
        }
        const long r = read(fd, b + n, 16384);
        if (r <= 0) {
            break;
        }
        n += (size_t)r;
    }
    close(fd);
    b[n] = '\0';
    *len = n;
    return b;
#endif
}

/* -- timers ------------------------------------------------------------------------------------------------ */

typedef struct timer {
    int           id;
    int           root;     /* the callback, rooted */
    int           args;     /* its extra arguments, an array, rooted */
    uint64_t      due;
    uint64_t      interval; /* 0: once */
    uint64_t      seq;
    struct timer *next;
} timer_t_;

static timer_t_ *timers;
static int       next_timer_id = 1;
static uint64_t  timer_seq;

static uint64_t now_for_timers(void)
{
    return virtual_time ? vclock : mono_us_raw() / 1000;
}

static void timer_insert(timer_t_ *t)
{
    timer_t_ **pp = &timers;
    while (*pp != NULL && ((*pp)->due < t->due || ((*pp)->due == t->due && (*pp)->seq < t->seq))) {
        pp = &(*pp)->next;
    }
    t->next = *pp;
    *pp     = t;
}

/* setTimeout (0), setInterval (1). */
static jsval set_timer(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
{
    (void)this_val;
    if (argc < 1 || !js_is_function(argv[0])) {
        return js_throw_type(rt, "The callback must be a function");
    }
    double delay = 0;
    if (argc > 1 && js_to_number(rt, argv[1], &delay) < 0) {
        return JS_EXCEPTION;
    }
    if (delay != delay || delay < 0) {
        delay = 0;
    }
    if (magic == 1 && delay < 1) {
        delay = 1;
    }
    timer_t_ *t = malloc(sizeof(timer_t_));
    if (t == NULL) {
        return js_throw_range(rt, "Out of memory");
    }
    t->id        = next_timer_id++;
    t->root      = js_root(rt, argv[0]);
    jsval extra  = js_new_array(rt, 0);
    for (int i = 2; i < argc; i++) {
        js_set_index(rt, extra, (uint32_t)(i - 2), argv[i]);
    }
    t->args     = js_root(rt, extra);
    t->due      = now_for_timers() + (uint64_t)delay;
    t->interval = magic == 1 ? (uint64_t)delay : 0;
    t->seq      = timer_seq++;
    timer_insert(t);
    return js_number(t->id);
}

static jsval clear_timer(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
{
    (void)this_val;
    (void)magic;
    double id = 0;
    if (argc < 1 || js_to_number(rt, argv[0], &id) < 0) {
        return JS_UNDEFINED;
    }
    for (timer_t_ **pp = &timers; *pp != NULL; pp = &(*pp)->next) {
        if ((*pp)->id == (int)id) {
            timer_t_ *t = *pp;
            *pp         = t->next;
            js_unroot(rt, t->root);
            js_unroot(rt, t->args);
            free(t);
            break;
        }
    }
    return JS_UNDEFINED;
}

static void report(js_rt *rt, const char *prefix)
{
    char msg[2048];
    js_describe(rt, js_exception(rt), msg, sizeof(msg));
    char line[2100];
    int  n = 0;
    for (const char *p = prefix; *p != '\0' && n < (int)sizeof(line) - 1; p++) {
        line[n++] = *p;
    }
    for (const char *p = msg; *p != '\0' && n < (int)sizeof(line) - 1; p++) {
        line[n++] = *p;
    }
    line[n] = '\0';
    h_print(NULL, JS_ERROR, line, (size_t)n);
}

/* Microtasks, then each timer as it comes due, until there are none. */
static void event_loop(js_rt *rt)
{
    js_run_jobs(rt);
    while (timers != NULL) {
        timer_t_ *t = timers;
        const uint64_t now = now_for_timers();
        if (t->due > now) {
            if (virtual_time) {
                vclock = t->due;
            } else {
                sleep_for(t->due - now);
            }
            continue;
        }
        timers = t->next;
        const jsval fn = js_rooted(rt, t->root), extra = js_rooted(rt, t->args);
        const uint32_t n = js_length(rt, extra);
        jsval argv[8];
        uint32_t k = n < 8 ? n : 8;
        for (uint32_t i = 0; i < k; i++) {
            argv[i] = js_get_index(rt, extra, i);
        }
        if (t->interval > 0) {
            t->due += t->interval;
            t->seq = timer_seq++;
            timer_insert(t);
        }
        if (js_call(rt, fn, JS_UNDEFINED, (int)k, argv, NULL) < 0) {
            report(rt, "Uncaught ");
        }
        if (t->interval == 0) {
            js_unroot(rt, t->root);
            js_unroot(rt, t->args);
            free(t);
        }
        js_run_jobs(rt);
    }
}

static void clear_all_timers(js_rt *rt)
{
    while (timers != NULL) {
        timer_t_ *t = timers;
        timers      = t->next;
        if (rt != NULL) {
            js_unroot(rt, t->root);
            js_unroot(rt, t->args);
        }
        free(t);
    }
}

/* -- a realm ------------------------------------------------------------------------------------------------ */

static jsval print_fn(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
{
    (void)this_val;
    (void)magic;
    char buf[4096];
    size_t o = 0;
    for (int i = 0; i < argc; i++) {
        if (i > 0 && o < sizeof(buf) - 1) {
            buf[o++] = ' ';
        }
        const int n = js_to_cstr(rt, argv[i], buf + o, sizeof(buf) - o);
        if (n < 0) {
            return JS_EXCEPTION;
        }
        o += (size_t)n;
    }
    h_print(NULL, JS_LOG, buf, o);
    return JS_UNDEFINED;
}

static js_rt *make_realm(void)
{
    js_host_t host;
    memset(&host, 0, sizeof(host));
    host.alloc      = h_alloc;
    host.free       = h_free;
    host.now_ms     = h_now_ms;
    host.mono_us    = h_mono_us;
    host.tz_minutes = h_tz;
    host.print      = h_print;
    host.random     = h_random;
#ifdef JS_HOST
    host.stack_size = (size_t)900 << 10;
#else
    host.stack_size = (size_t)200 << 10;
#endif
    js_rt *rt = js_rt_new(&host, NULL, (size_t)192 << 20);
    if (rt == NULL) {
        return NULL;
    }
    const jsval g = js_global(rt);
    js_def_func(rt, g, "setTimeout", set_timer, 2, 0);
    js_def_func(rt, g, "setInterval", set_timer, 2, 1);
    js_def_func(rt, g, "clearTimeout", clear_timer, 1, 0);
    js_def_func(rt, g, "clearInterval", clear_timer, 1, 0);
    js_def_func(rt, g, "print", print_fn, 1, 0);
    js_set_budget(rt, 0);
    return rt;
}

/* -- running ------------------------------------------------------------------------------------------------ */

static int run_file(const char *path)
{
    size_t len;
    char  *src = read_file(path, &len);
    if (src == NULL) {
        print_str("js: cannot read ");
        print_str(path);
        print_str("\n");
        return 1;
    }
    js_rt *rt = make_realm();
    if (rt == NULL) {
        print_str("js: out of memory\n");
        free(src);
        return 1;
    }
    int status = 0;
    if (js_eval(rt, src, len, path, NULL) < 0) {
        report(rt, "Uncaught ");
        status = 1;
    }
    event_loop(rt);
    clear_all_timers(rt);
    js_rt_free(rt);
    free(src);
    return status;
}

static int run_code(const char *code)
{
    js_rt *rt = make_realm();
    if (rt == NULL) {
        return 1;
    }
    jsval r;
    int   status = 0;
    if (js_eval(rt, code, strlen(code), "<command line>", &r) < 0) {
        report(rt, "Uncaught ");
        status = 1;
    } else if (!js_is_undefined(r)) {
        const jsval s = js_inspect(rt, r);
        char        buf[8192];
        js_to_cstr(rt, s, buf, sizeof(buf));
        h_print(NULL, JS_LOG, buf, strlen(buf));
    }
    event_loop(rt);
    clear_all_timers(rt);
    js_rt_free(rt);
    return status;
}

static int read_line(char *buf, size_t cap)
{
#ifdef JS_HOST
    if (fgets(buf, (int)cap, stdin) == NULL) {
        return -1;
    }
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
        buf[--n] = '\0';
    }
    return (int)n;
#else
    return readline(buf, cap);
#endif
}

static int repl(void)
{
    js_rt *rt = make_realm();
    if (rt == NULL) {
        return 1;
    }
    print_str("nyrf JavaScript. .exit to leave; a line left open continues on the next.\n");
    char  *pending = NULL;
    size_t plen    = 0;
    char   line[2048];
    for (;;) {
        print_str(pending != NULL ? "... " : "> ");
        const int n = read_line(line, sizeof(line));
        if (n < 0) {
            break;
        }
        if (pending == NULL && strcmp(line, ".exit") == 0) {
            break;
        }
        char *src = malloc(plen + (size_t)n + 2);
        if (src == NULL) {
            break;
        }
        if (pending != NULL) {
            memcpy(src, pending, plen);
        }
        memcpy(src + plen, line, (size_t)n);
        src[plen + (size_t)n]     = '\n';
        src[plen + (size_t)n + 1] = '\0';
        free(pending);
        pending = NULL;
        const size_t total = plen + (size_t)n + 1;
        plen               = 0;
        jsval r;
        if (js_eval(rt, src, total, "<repl>", &r) < 0) {
            char msg[2048];
            js_describe(rt, js_exception(rt), msg, sizeof(msg));
            if (strstr(msg, "Unexpected end of input") != NULL || strstr(msg, "Unterminated template") != NULL) {
                pending = src;
                plen    = total;
                continue;
            }
            print_str("Uncaught ");
            print_str(msg);
            print_str("\n");
        } else {
            const jsval s = js_inspect(rt, r);
            char        buf[8192];
            js_to_cstr(rt, s, buf, sizeof(buf));
            print_str(buf);
            print_str("\n");
        }
        free(src);
        event_loop(rt);
    }
    free(pending);
    clear_all_timers(rt);
    js_rt_free(rt);
    return 0;
}

/* -- the tests -------------------------------------------------------------------------------------------- */

typedef struct {
    int files, files_ok, lines, lines_ok;
} tally_t;

static int count_lines(const char *s, size_t n)
{
    int k = 0;
    for (size_t i = 0; i < n; i++) {
        k += s[i] == '\n';
    }
    if (n > 0 && s[n - 1] != '\n') {
        k++;
    }
    return k;
}

static void test_one(const char *dir, const char *name, tally_t *t, int verbose)
{
    char path[512], exp_path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    snprintf(exp_path, sizeof(exp_path), "%s/%.*s.expected", dir, (int)(strlen(name) - 3), name);
    size_t elen;
    char  *expected = read_file(exp_path, &elen);
    size_t slen;
    char  *src = read_file(path, &slen);
    if (expected == NULL || src == NULL) {
        free(expected);
        free(src);
        return;
    }
    out_len      = 0;
    virtual_time = 1;
    vclock       = 0;
    js_rt *rt    = make_realm();
    if (rt != NULL) {
        js_set_budget(rt, 400000000);
        if (js_eval(rt, src, slen, name, NULL) < 0) {
            report(rt, "Uncaught ");
        }
        event_loop(rt);
        clear_all_timers(rt);
        js_rt_free(rt);
    }
    virtual_time = 0;
    /* Line by line. */
    const int want = count_lines(expected, elen);
    int       ok   = 0, shown = 0;
    size_t    a = 0, b = 0;
    for (int i = 0; i < want; i++) {
        size_t ae = a, be = b;
        while (ae < elen && expected[ae] != '\n') {
            ae++;
        }
        while (be < out_len && out_buf[be] != '\n') {
            be++;
        }
        const int same = b < out_len + 1 && ae - a == be - b && memcmp(expected + a, out_buf + b, ae - a) == 0;
        if (same) {
            ok++;
        } else if (verbose && shown < 6) {
            printf("  %s:%d\n    want: %.*s\n    got:  %.*s\n", name, i + 1, (int)(ae - a), expected + a,
                   b < out_len ? (int)(be - b) : 9, b < out_len ? out_buf + b : "(nothing)");
            shown++;
        }
        a = ae + 1;
        b = be < out_len ? be + 1 : be;
    }
    t->files++;
    t->files_ok += ok == want;
    t->lines += want;
    t->lines_ok += ok;
    printf("%-28s %4d/%-4d %s\n", name, ok, want, ok == want ? "ok" : "FAIL");
    free(expected);
    free(src);
}

static int name_less(const char *a, const char *b)
{
    return strcmp(a, b) < 0;
}

static int run_tests(const char *dir, int verbose, const char *only)
{
    char  *names[256];
    int    n = 0;
#ifdef JS_HOST
#ifdef _WIN32
    char pattern[600];
    snprintf(pattern, sizeof(pattern), "%s\\*.js", dir);
    WIN32_FIND_DATAA fd;
    HANDLE           h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (n < 256) {
                names[n++] = strdup(fd.cFileName);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir);
    if (d != NULL) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const size_t l = strlen(e->d_name);
            if (l > 3 && strcmp(e->d_name + l - 3, ".js") == 0 && n < 256) {
                names[n++] = strdup(e->d_name);
            }
        }
        closedir(d);
    }
#endif
#else
    dirent_t e;
    for (uint64_t i = 0; readdir(dir, i, &e) > 0; i++) {
        const size_t l = strlen(e.name);
        if (l > 3 && strcmp(e.name + l - 3, ".js") == 0 && n < 256) {
            names[n] = malloc(l + 1);
            if (names[n] != NULL) {
                memcpy(names[n], e.name, l + 1);
                n++;
            }
        }
    }
#endif
    for (int i = 1; i < n; i++) {
        char *x = names[i];
        int   j = i - 1;
        while (j >= 0 && name_less(x, names[j])) {
            names[j + 1] = names[j];
            j--;
        }
        names[j + 1] = x;
    }
    tally_t t = { 0, 0, 0, 0 };
    out_buf   = malloc(4096);
    out_cap   = 4096;
    out_len   = 0;
    const uint64_t t0 = mono_us_raw();
    for (int i = 0; i < n; i++) {
        if (only == NULL || strstr(names[i], only) != NULL) {
            test_one(dir, names[i], &t, verbose);
        }
        free(names[i]);
    }
    free(out_buf);
    out_buf = NULL;
    const uint64_t ms = (mono_us_raw() - t0) / 1000;
    printf("\n%d of %d files, %d of %d assertions passed (%d.%d%%) in %u ms\n", t.files_ok, t.files, t.lines_ok, t.lines,
           t.lines ? t.lines_ok * 100 / t.lines : 0, t.lines ? (t.lines_ok * 1000 / t.lines) % 10 : 0, (unsigned)ms);
    return t.lines_ok == t.lines ? 0 : 1;
}

static void load_tz(void)
{
    size_t len;
    char  *s = read_file("/home/root/.config/timezone", &len);
    if (s == NULL) {
        return;
    }
    /* "UTC+2" or "UTC-3:30" */
    const char *p = s;
    while (*p != '\0' && *p != '+' && *p != '-') {
        p++;
    }
    if (*p != '\0') {
        const int sign = *p == '-' ? -1 : 1;
        int       h = 0, m = 0;
        p++;
        while (*p >= '0' && *p <= '9') {
            h = h * 10 + (*p++ - '0');
        }
        if (*p == ':') {
            p++;
            while (*p >= '0' && *p <= '9') {
                m = m * 10 + (*p++ - '0');
            }
        }
        tz_minutes_value = sign * (h * 60 + m);
    }
    free(s);
}

int main(int argc, char **argv)
{
    load_tz();
    if (argc >= 2 && (strcmp(argv[1], "-t") == 0 || strcmp(argv[1], "--test") == 0)) {
        const char *dir  = argc >= 3 && argv[2][0] != '-' ? argv[2] : "/usr/share/js-tests";
        int         verbose = 0;
        const char *only = NULL;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-v") == 0) {
                verbose = 1;
            } else if (strncmp(argv[i], "--only=", 7) == 0) {
                only = argv[i] + 7;
            }
        }
        return run_tests(dir, verbose, only);
    }
    if (argc >= 3 && strcmp(argv[1], "-e") == 0) {
        return run_code(argv[2]);
    }
    if (argc >= 2) {
        return run_file(argv[1]);
    }
    return repl();
}
