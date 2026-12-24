/* sys.c: the system calls, exit and atexit, errno, setjmp, signals.
 *
 * stdout keeps what it is given until a line ends (stdio.c). Anything that
 * lets the world see the program - a raw write, a wait, reading a key,
 * starting another program, ending - empties it first, so its order with
 * those stays the order the program wrote it in. */

int errno;

static void __flush_stdout(void);

long write(int fd, const void *buf, size_t n)
{
    if (fd == 1 || fd == 2) {
        __flush_stdout();
    }
    return __syscall(1, fd, buf, n);
}

long read(int fd, void *buf, size_t n)
{
    if (fd == 0) {
        __flush_stdout();
    }
    return __syscall(2, fd, buf, n);
}

int      open(const char *path, int mode) { return __syscall(3, path, mode); }
int      close(int fd) { return __syscall(4, fd); }
int      getpid(void) { return __syscall(5); }
uint64_t uptime_ns(void) { return __syscall(8); }
void    *sbrk(long inc) { return (void *)__syscall(9, inc); }
int      readdir(const char *path, uint64_t i, dirent_t *out) { return __syscall(10, path, i, out); }
int      getcwd(char *buf, size_t n) { return __syscall(11, buf, n); }
int      sysinfo(sysinfo_t *out) { return __syscall(14, out); }
int      stat(const char *path, stat_t *out) { return __syscall(19, path, out); }
int      unlink(const char *path) { return __syscall(20, path); }
int      mkdir(const char *path) { return __syscall(21, path); }
int      rename(const char *from, const char *to) { return __syscall(22, from, to); }
long     lseek(int fd, long offset, int whence) { return __syscall(23, fd, offset, whence); }
int      chdir(const char *path) { return __syscall(24, path); }
int      isatty(int fd) { return __syscall(18, fd) == 1; }

long __time_ptr(long *t, ...)
{
    long now = __syscall(6);
    if (t != NULL) {
        *t = now;
    }
    return now;
}

void sleep_ms(uint64_t ms)
{
    __flush_stdout();
    __syscall(7, ms);
}

void yield(void)
{
    __flush_stdout();
    __syscall(12);
}

int getkey(uint64_t timeout_ms)
{
    __flush_stdout();
    return __syscall(13, timeout_ms);
}

int spawn(const char *path, char **argv)
{
    __flush_stdout();
    return __syscall(15, path, argv);
}

int wait(int pid, int *status)
{
    __flush_stdout();
    return __syscall(16, pid, status);
}

void termsize(int *cols, int *rows)
{
    long r = __syscall(17);
    *cols  = r > 0 ? (int)(r & 0xFFFF) : 80;
    *rows  = r > 0 ? (int)((r >> 16) & 0xFFFF) : 24;
}

int readline(char *buf, size_t cap)
{
    long n = read(0, buf, cap - 1);
    if (n <= 0) {
        return -1;
    }
    if (buf[n - 1] == '\n') {
        n--;
    }
    buf[n] = 0;
    return (int)n;
}

/* -- the end of a program -- */

static void (*atexit_fns[32])(void);
static int  natexit;
static int  exiting;

int atexit(void (*fn)(void))
{
    if (natexit == 32) {
        return -1;
    }
    atexit_fns[natexit++] = fn;
    return 0;
}

static void __flush_all(void);

/* The C shell's: its entry's memory written out before anything else at exit (repl.c). */
void (*__repl_save_hook)(void);

void exit(int status)
{
    if (__repl_save_hook != NULL) {
        void (*h)(void)  = __repl_save_hook;
        __repl_save_hook = NULL;
        h();
    }
    if (!exiting) {
        exiting = 1;
        while (natexit > 0) {
            atexit_fns[--natexit]();
        }
        __flush_all();
    }
    __syscall(0, status);
    for (;;) {
    }
}

void _Exit(int status)
{
    __syscall(0, status);
    for (;;) {
    }
}

void abort(void)
{
    __flush_all();
    __syscall(1, 2, "abort\n", 6);
    _Exit(134);
}

void __assert_fail(const char *expr, const char *file, int line, const char *func)
{
    __flush_all();
    char msg[512];
    int  n = snprintf(msg, sizeof(msg), "%s:%d: %s: assertion '%s' failed\n", file, line, func, expr);
    __syscall(1, 2, msg, n);
    _Exit(134);
}

/* -- setjmp's other half -- */

void longjmp(jmp_buf b, int v)
{
    __builtin_longjmp(b, v);
}

void _longjmp(jmp_buf b, int v)
{
    __builtin_longjmp(b, v);
}

void siglongjmp(sigjmp_buf b, int v)
{
    __builtin_longjmp(b, v);
}

/* -- signals: kept, and raised by hand -- */

static sighandler_t handlers[32];

sighandler_t signal(int sig, sighandler_t handler)
{
    if (sig <= 0 || sig >= 32) {
        errno = EINVAL;
        return SIG_ERR;
    }
    sighandler_t old = handlers[sig];
    handlers[sig]    = handler;
    return old;
}

int raise(int sig)
{
    if (sig <= 0 || sig >= 32) {
        errno = EINVAL;
        return -1;
    }
    sighandler_t h = handlers[sig];
    if (h == SIG_IGN) {
        return 0;
    }
    if (h == SIG_DFL) {
        __flush_all();
        _Exit(128 + sig);
    }
    handlers[sig] = SIG_DFL;
    h(sig);
    return 0;
}

/* -- the environment: nyrf passes none, so it starts empty -- */

static char **env_names, **env_values;
static int    nenv, cap_env;

char *getenv(const char *name)
{
    for (int i = 0; i < nenv; i++) {
        if (strcmp(env_names[i], name) == 0) {
            return env_values[i];
        }
    }
    return NULL;
}

int setenv(const char *name, const char *value, int overwrite)
{
    if (name == NULL || name[0] == '\0' || strchr(name, '=') != NULL) {
        errno = EINVAL;
        return -1;
    }
    for (int i = 0; i < nenv; i++) {
        if (strcmp(env_names[i], name) == 0) {
            if (overwrite) {
                free(env_values[i]);
                env_values[i] = strdup(value);
            }
            return 0;
        }
    }
    if (nenv == cap_env) {
        cap_env    = cap_env ? cap_env * 2 : 8;
        env_names  = realloc(env_names, sizeof(char *) * cap_env);
        env_values = realloc(env_values, sizeof(char *) * cap_env);
    }
    env_names[nenv]  = strdup(name);
    env_values[nenv] = strdup(value);
    nenv++;
    return 0;
}

int unsetenv(const char *name)
{
    for (int i = 0; i < nenv; i++) {
        if (strcmp(env_names[i], name) == 0) {
            free(env_names[i]);
            free(env_values[i]);
            env_names[i]  = env_names[nenv - 1];
            env_values[i] = env_values[nenv - 1];
            nenv--;
            return 0;
        }
    }
    return 0;
}

/* A command as a program: its words, the first a program in /bin or a path.
 * nyrf's shell is in the kernel, so its builtins cannot be run this way. */
int system(const char *command)
{
    if (command == NULL) {
        return 1;
    }
    char  buf[512];
    char *argv[32];
    int   argc = 0;
    snprintf(buf, sizeof(buf), "%s", command);
    char *p = buf;
    while (*p && argc < 31) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            break;
        }
        char q = 0;
        if (*p == '"' || *p == '\'') {
            q = *p++;
        }
        argv[argc++] = p;
        while (*p && (q ? *p != q : (*p != ' ' && *p != '\t'))) {
            p++;
        }
        if (*p) {
            *p++ = '\0';
        }
    }
    argv[argc] = NULL;
    if (argc == 0) {
        return 0;
    }
    int pid = spawn(argv[0], argv);
    if (pid < 0) {
        return 127 << 8;
    }
    int status = 0;
    wait(pid, &status);
    return status << 8;
}

/* -- the C locale -- */

char *setlocale(int category, const char *locale)
{
    if (locale == NULL || locale[0] == '\0' || strcmp(locale, "C") == 0 || strcmp(locale, "POSIX") == 0) {
        return "C";
    }
    return NULL;
}

struct lconv *localeconv(void)
{
    static struct lconv c = { ".", "", "", "", "", "", "", "", "", "", 127, 127, 127, 127, 127, 127, 127, 127 };
    return &c;
}
