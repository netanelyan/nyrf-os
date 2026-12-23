/* httpd: a folder, shared over HTTP - files to and from the computer nyrf
 * runs on, with nothing but a browser there.
 *
 *   GET a folder    a page listing it, with a form to upload into it
 *   GET a file      the file, its type by its name
 *   POST a folder   the files of a multipart/form-data body (that form's)
 *                   saved into it
 *   PUT a path      the body saved as that file: curl -T file URL
 *
 * One task, one connection at a time, each closed after its answer: a
 * browser's few at once wait their turn in the listener's queue. Every path
 * stays inside the folder shared - a "..", or anything that would climb
 * above it, is refused. There is no password: under QEMU only the host can
 * reach it (make run forwards its port 8080), but on a real network anyone
 * on it could, so it runs only while asked to. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/httpd.h>
#include <kernel/net.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define HEAD_MAX (16 * 1024)
#define BODY_MAX (64u * 1024 * 1024)

static char          root[VFS_PATH_MAX];
static uint16_t      port;
static int           listener = -1;
static volatile int  running, stopping;
static uint64_t      requests;

/* -- the answer ---------------------------------------------------------------------------- */

static void send_all(int c, const void *data, size_t len)
{
    if (len > 0) {
        tcp_send(c, data, len);
    }
}

static void respond(int c, int status, const char *reason, const char *type, const void *body, size_t len,
                    const char *extra)
{
    char head[512];
    const int n = ksnprintf(head, sizeof(head),
                            "HTTP/1.1 %d %s\r\nServer: nyrf\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
                            "Cache-Control: no-store\r\nConnection: close\r\n%s\r\n",
                            status, reason, type, (unsigned long)len, extra != NULL ? extra : "");
    send_all(c, head, (size_t)n);
    send_all(c, body, len);
}

static void error_page(int c, int status, const char *reason, const char *why)
{
    char page[512];
    const int n = ksnprintf(page, sizeof(page),
                            "<!doctype html><meta charset=utf-8><title>%d</title>"
                            "<body style=\"font:15px system-ui;margin:60px;color:#222\"><h2>%d %s</h2><p>%s</p>",
                            status, status, reason, why);
    respond(c, status, reason, "text/html; charset=utf-8", page, (size_t)n, NULL);
}

static const char *type_of(const char *name)
{
    static const struct {
        const char *ext, *type;
    } types[] = {
        { ".html", "text/html; charset=utf-8" }, { ".htm", "text/html; charset=utf-8" },
        { ".txt", "text/plain; charset=utf-8" }, { ".md", "text/plain; charset=utf-8" },
        { ".c", "text/plain; charset=utf-8" },   { ".h", "text/plain; charset=utf-8" },
        { ".sh", "text/plain; charset=utf-8" },  { ".nysh", "text/plain; charset=utf-8" },
        { ".css", "text/css" },                  { ".js", "text/javascript" },
        { ".json", "application/json" },         { ".png", "image/png" },
        { ".jpg", "image/jpeg" },                { ".jpeg", "image/jpeg" },
        { ".gif", "image/gif" },                 { ".svg", "image/svg+xml" },
        { ".pdf", "application/pdf" },           { ".wav", "audio/wav" },
        { ".mp3", "audio/mpeg" },                { ".zip", "application/zip" },
        { ".gz", "application/gzip" },           { ".tar", "application/x-tar" },
    };
    const size_t n = strlen(name);
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        const size_t k = strlen(types[i].ext);
        if (n > k && strcmp(name + n - k, types[i].ext) == 0) {
            return types[i].type;
        }
    }
    return strchr(name, '.') == NULL && name[0] != '\0' ? "text/plain; charset=utf-8" : "application/octet-stream";
}

/* -- paths --------------------------------------------------------------------------------- */

static int hexval(char ch)
{
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

/* The URL's path, decoded and made a path under the folder shared: 0 if it
 * cannot be one. Also the URL path itself, cleaned, for links. */
static int map_path(const char *target, char *fs, size_t cap, char *url, size_t ucap)
{
    char   dec[VFS_PATH_MAX];
    size_t n = 0;
    for (const char *p = target; *p != '\0' && *p != '?' && *p != '#'; p++) {
        char ch = *p;
        if (ch == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
            ch = (char)(hexval(p[1]) << 4 | hexval(p[2]));
            p += 2;
        }
        if (ch == '\0' || n + 1 >= sizeof(dec)) {
            return 0;
        }
        dec[n++] = ch;
    }
    dec[n] = '\0';
    if (dec[0] != '/') {
        return 0;
    }
    /* Each piece: no ".." and no "." - nothing that could leave the folder. */
    char   clean[VFS_PATH_MAX];
    size_t m = 0;
    for (const char *p = dec; *p != '\0';) {
        while (*p == '/') {
            p++;
        }
        const char *seg = p;
        while (*p != '\0' && *p != '/') {
            p++;
        }
        const size_t len = (size_t)(p - seg);
        if (len == 0) {
            break;
        }
        if ((len == 1 && seg[0] == '.') || (len == 2 && seg[0] == '.' && seg[1] == '.') || m + len + 2 >= sizeof(clean)) {
            return 0;
        }
        clean[m++] = '/';
        memcpy(clean + m, seg, len);
        m += len;
    }
    clean[m] = '\0';
    ksnprintf(url, ucap, "%s", m == 0 ? "/" : clean);
    return ksnprintf(fs, cap, "%s%s", strcmp(root, "/") == 0 && m > 0 ? "" : root, clean) < (int)cap;
}

/* For an href: everything but the safe characters as %xx. */
static size_t url_encode(char *out, size_t cap, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t            n     = 0;
    for (; *s != '\0' && n + 4 < cap; s++) {
        const unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("/-._~", ch)) {
            out[n++] = (char)ch;
        } else {
            out[n++] = '%', out[n++] = hex[ch >> 4], out[n++] = hex[ch & 15];
        }
    }
    out[n] = '\0';
    return n;
}

/* -- the listing ------------------------------------------------------------------------------ */

typedef struct {
    char  *p;
    size_t n, cap;
} buf_t;

static void put(buf_t *b, const char *s, size_t len)
{
    if (b->n + len + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 8192;
        while (cap < b->n + len + 1) {
            cap *= 2;
        }
        char *np = kmalloc(cap);
        if (np == NULL) {
            return;
        }
        memcpy(np, b->p, b->n);
        kfree(b->p);
        b->p = np, b->cap = cap;
    }
    memcpy(b->p + b->n, s, len);
    b->n += len;
    b->p[b->n] = '\0';
}

static void puts_(buf_t *b, const char *s)
{
    put(b, s, strlen(s));
}

static void put_escaped(buf_t *b, const char *s)
{
    for (; *s != '\0'; s++) {
        switch (*s) {
        case '<': puts_(b, "&lt;"); break;
        case '>': puts_(b, "&gt;"); break;
        case '&': puts_(b, "&amp;"); break;
        case '"': puts_(b, "&quot;"); break;
        default: put(b, s, 1); break;
        }
    }
}

static void human(char *out, size_t cap, uint64_t n)
{
    if (n < 1024) {
        ksnprintf(out, cap, "%lu B", (unsigned long)n);
    } else if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu.%lu KB", (unsigned long)(n / 1024), (unsigned long)(n % 1024 * 10 / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n >> 20), (unsigned long)((n & 0xFFFFF) * 10 >> 20));
    }
}

static const char page_style[] =
    "<style>"
    ":root{--bg:#f5f6f9;--card:#fff;--ink:#1b1d24;--dim:#6b7080;--line:#e3e5eb;--acc:#5b7cfa}"
    "@media(prefers-color-scheme:dark){:root{--bg:#141519;--card:#1d1e24;--ink:#eceef4;--dim:#8a8e9c;--line:#2c2d35}}"
    "*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.5 system-ui,sans-serif}"
    "header{display:flex;align-items:center;gap:12px;padding:18px 28px;border-bottom:1px solid var(--line)}"
    ".mark{width:26px;height:26px;border-radius:7px;background:linear-gradient(135deg,#8b7cff,#4fc3f7)}"
    "header b{font-size:16px}header span{color:var(--dim)}"
    "main{max-width:860px;margin:28px auto;padding:0 20px}"
    ".crumbs{margin-bottom:14px;color:var(--dim)}.crumbs a{color:var(--ink);text-decoration:none}"
    ".card{background:var(--card);border:1px solid var(--line);border-radius:14px;overflow:hidden}"
    "table{width:100%;border-collapse:collapse}td{padding:10px 16px;border-top:1px solid var(--line)}"
    "tr:first-child td{border-top:0}td.s,td.d{color:var(--dim);white-space:nowrap;text-align:right;width:1%}"
    "a.n{color:var(--ink);text-decoration:none;display:flex;align-items:center;gap:10px}a.n:hover{color:var(--acc)}"
    ".i{width:18px;height:14px;border-radius:3px;flex:none;background:var(--acc);opacity:.85}"
    ".f{width:14px;height:17px;border-radius:2px;flex:none;border:1.5px solid var(--dim)}"
    ".drop{margin-top:18px;border:2px dashed var(--line);border-radius:14px;padding:22px;text-align:center;color:var(--dim)}"
    ".drop.on{border-color:var(--acc);color:var(--ink)}"
    "button,.pick{font:inherit;border:0;border-radius:9px;padding:8px 16px;background:var(--acc);color:#fff;cursor:pointer}"
    ".empty{padding:28px;text-align:center;color:var(--dim)}"
    "</style>";

static const char page_script[] =
    "<script>"
    "const d=document.querySelector('.drop'),f=d.querySelector('form'),i=f.querySelector('input');"
    "i.onchange=()=>f.submit();"
    "['dragenter','dragover'].forEach(e=>document.addEventListener(e,v=>{v.preventDefault();d.classList.add('on')}));"
    "document.addEventListener('dragleave',v=>{if(!v.relatedTarget)d.classList.remove('on')});"
    "document.addEventListener('drop',v=>{v.preventDefault();i.files=v.dataTransfer.files;f.submit()});"
    "</script>";

static void listing(int c, const char *fs, const char *url, vfs_node_t *dir)
{
    buf_t b = { 0 };
    char  shown[VFS_PATH_MAX], tmp[VFS_PATH_MAX * 3];
    puts_(&b, "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content=\"width=device-width\">"
              "<title>nyrf: ");
    put_escaped(&b, url);
    puts_(&b, "</title>");
    puts_(&b, page_style);
    puts_(&b, "</head><body><header><div class=mark></div><b>nyrf</b><span>shared: ");
    ksnprintf(shown, sizeof(shown), "%s", root);
    put_escaped(&b, shown);
    puts_(&b, "</span></header><main><div class=crumbs><a href=\"/\">Shared</a>");
    /* The path above, a link a piece. */
    for (const char *p = url + 1; *p != '\0';) {
        const char *end = strchr(p, '/');
        const size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
        char         piece[VFS_NAME_MAX + 1], upto[VFS_PATH_MAX];
        ksnprintf(piece, sizeof(piece), "%.*s", (int)len, p);
        ksnprintf(upto, sizeof(upto), "%.*s", (int)(p + len - url), url);
        puts_(&b, " / <a href=\"");
        url_encode(tmp, sizeof(tmp), upto);
        puts_(&b, tmp);
        puts_(&b, "/\">");
        put_escaped(&b, piece);
        puts_(&b, "</a>");
        p += len;
        while (*p == '/') {
            p++;
        }
    }
    puts_(&b, "</div><div class=card><table>");
    if (strcmp(url, "/") != 0) {
        puts_(&b, "<tr><td><a class=n href=\"../\"><span class=i></span>..</a></td><td class=s></td><td class=d></td></tr>");
    }
    /* Folders first, then files; each its size and when it last changed. */
    int shown_any = 0;
    for (int pass = 0; pass < 2; pass++) {
        vfs_dirent_t e;
        for (uint64_t i = 0;; i++) {
            vfs_lock();
            const int more = vfs_readdir(dir, i, &e);
            vfs_unlock();
            if (more <= 0) {
                break;
            }
            if (e.name[0] == '.' || (e.type == VFS_DIR) != (pass == 0)) {
                continue;
            }
            shown_any = 1;
            char href[VFS_PATH_MAX], size[24], date[32];
            ksnprintf(href, sizeof(href), "%s%s%s%s", strcmp(url, "/") == 0 ? "" : url, "/", e.name,
                      e.type == VFS_DIR ? "/" : "");
            url_encode(tmp, sizeof(tmp), href);
            if (e.type == VFS_DIR) {
                size[0] = '\0';
            } else {
                human(size, sizeof(size), e.size);
            }
            const uint64_t t = e.mtime;
            int64_t        z = (int64_t)(t / 86400) + 719468;
            const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
            const unsigned doe = (unsigned)(z - era * 146097);
            const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const unsigned mp  = (5 * doy + 2) / 153;
            const unsigned day = doy - (153 * mp + 2) / 5 + 1, mon = mp < 10 ? mp + 3 : mp - 9;
            static const char *const mname[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
            ksnprintf(date, sizeof(date), "%u %s %02u:%02u", day, mname[(mon + 11) % 12], (unsigned)(t % 86400 / 3600),
                      (unsigned)(t % 3600 / 60));
            puts_(&b, "<tr><td><a class=n href=\"");
            puts_(&b, tmp);
            puts_(&b, e.type == VFS_DIR ? "\"><span class=i></span>" : "\" download><span class=f></span>");
            put_escaped(&b, e.name);
            puts_(&b, "</a></td><td class=s>");
            puts_(&b, size);
            puts_(&b, "</td><td class=d>");
            puts_(&b, t != 0 ? date : "");
            puts_(&b, "</td></tr>");
        }
    }
    puts_(&b, "</table>");
    if (!shown_any) {
        puts_(&b, "<div class=empty>Nothing here yet.</div>");
    }
    puts_(&b, "</div><div class=drop><form method=post enctype=multipart/form-data>"
              "<p>Drop files anywhere on this page to put them here, or</p>"
              "<label class=pick>Choose files<input type=file name=f multiple hidden></label> "
              "<noscript><button>Upload</button></noscript></form></div></main>");
    puts_(&b, page_script);
    puts_(&b, "</body></html>");
    (void)fs;
    respond(c, 200, "OK", "text/html; charset=utf-8", b.p != NULL ? b.p : "", b.n, NULL);
    kfree(b.p);
}

/* -- receiving ------------------------------------------------------------------------------------ */

/* A file's name from a part's headers - its last piece only, so that no
 * upload can name a path. 0 if it has none that will do. */
static int part_name(const char *h, size_t hl, char *out, size_t cap)
{
    for (size_t i = 0; i + 10 < hl; i++) {
        if (memcmp(h + i, "filename=\"", 10) != 0) {
            continue;
        }
        const char *s = h + i + 10;
        const char *e = s;
        while (e < h + hl && *e != '"') {
            e++;
        }
        const char *base = s;
        for (const char *p = s; p < e; p++) {
            base = *p == '/' || *p == '\\' ? p + 1 : base;
        }
        const size_t n = (size_t)(e - base);
        if (n == 0 || n >= cap || (n <= 2 && base[0] == '.' && (n == 1 || base[1] == '.'))) {
            return 0;
        }
        for (size_t k = 0; k < n; k++) {
            out[k] = (unsigned char)base[k] < 0x20 ? '_' : base[k];
        }
        out[n] = '\0';
        return 1;
    }
    return 0;
}

static const char *find(const char *hay, size_t hn, const char *needle, size_t nn)
{
    for (size_t i = 0; nn <= hn && i <= hn - nn; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, nn) == 0) {
            return hay + i;
        }
    }
    return NULL;
}

/* The files of a multipart/form-data body, into fs: how many. */
static int save_parts(const char *fs, const char *body, size_t len, const char *boundary)
{
    char      delim[96];
    const int dl = ksnprintf(delim, sizeof(delim), "--%s", boundary);
    int       saved = 0;
    const char *p = find(body, len, delim, (size_t)dl);
    while (p != NULL) {
        p += dl;
        if (p + 2 > body + len || (p[0] == '-' && p[1] == '-')) {
            break; /* the closing delimiter */
        }
        const char *hstart = p + 2; /* past CRLF */
        const char *hend   = find(hstart, (size_t)(body + len - hstart), "\r\n\r\n", 4);
        if (hend == NULL) {
            break;
        }
        const char *data = hend + 4;
        char        cr[100];
        const int   cl   = ksnprintf(cr, sizeof(cr), "\r\n%s", delim);
        const char *next = find(data, (size_t)(body + len - data), cr, (size_t)cl);
        if (next == NULL) {
            break;
        }
        char name[VFS_NAME_MAX];
        if (part_name(hstart, (size_t)(hend - hstart), name, sizeof(name))) {
            char path[VFS_PATH_MAX];
            ksnprintf(path, sizeof(path), "%s/%s", fs, name);
            if (vfs_write_file(path, NULL, data, (uint64_t)(next - data), 0) == VFS_OK) {
                saved++;
                serial_printf("[httpd] saved %s, %u bytes\n", path, (uint64_t)(next - data));
            }
        }
        p = next + 2;
    }
    return saved;
}

/* The rest of a body whose first `have` bytes came with the head. */
static char *read_body(int c, const char *got, size_t have, size_t len)
{
    char *body = kmalloc(len + 1);
    if (body == NULL) {
        return NULL;
    }
    memcpy(body, got, have);
    while (have < len) {
        const int64_t n = tcp_recv(c, body + have, len - have, 10000);
        if (n <= 0) {
            kfree(body);
            return NULL;
        }
        have += (size_t)n;
    }
    body[len] = '\0';
    return body;
}

/* -- one request ------------------------------------------------------------------------------------ */

/* A header's value, in head: 0 if it is not there. */
static int header(const char *head, const char *name, char *out, size_t cap)
{
    const size_t nl = strlen(name);
    for (const char *line = strstr(head, "\r\n"); line != NULL; line = strstr(line + 2, "\r\n")) {
        const char *h = line + 2;
        size_t      k = 0;
        while (k < nl && h[k] != '\0' && (h[k] | 0x20) == (name[k] | 0x20)) {
            k++;
        }
        if (k == nl && h[k] == ':') {
            h += k + 1;
            while (*h == ' ') {
                h++;
            }
            size_t n = 0;
            while (h[n] != '\0' && h[n] != '\r' && n + 1 < cap) {
                out[n] = h[n];
                n++;
            }
            out[n] = '\0';
            return 1;
        }
    }
    return 0;
}

static void serve_one(int c)
{
    static char head[HEAD_MAX + 1];
    size_t      have = 0;
    const char *end  = NULL;
    while (end == NULL && have < HEAD_MAX) {
        const int64_t n = tcp_recv(c, head + have, HEAD_MAX - have, 5000);
        if (n <= 0) {
            return;
        }
        have += (size_t)n;
        head[have] = '\0';
        end        = strstr(head, "\r\n\r\n");
    }
    if (end == NULL) {
        error_page(c, 431, "Request Header Fields Too Large", "That request was too long.");
        return;
    }
    requests++;
    const size_t hlen = (size_t)(end - head) + 4;
    char         method[8], target[VFS_PATH_MAX * 3];
    int          i = 0, j = 0;
    while (head[i] != ' ' && head[i] != '\0' && i < 7) {
        method[i] = head[i];
        i++;
    }
    method[i] = '\0';
    while (head[i] == ' ') {
        i++;
    }
    while (head[i] != ' ' && head[i] != '\r' && head[i] != '\0' && j + 1 < (int)sizeof(target)) {
        target[j++] = head[i++];
    }
    target[j] = '\0';

    char fs[VFS_PATH_MAX], url[VFS_PATH_MAX];
    if (!map_path(target, fs, sizeof(fs), url, sizeof(url))) {
        error_page(c, 403, "Forbidden", "That path is not inside the folder shared.");
        return;
    }
    char value[160];
    uint64_t clen = 0;
    if (header(head, "Content-Length", value, sizeof(value))) {
        for (const char *p = value; *p >= '0' && *p <= '9' && clen <= BODY_MAX; p++) {
            clen = clen * 10 + (uint64_t)(*p - '0');
        }
    }
    vfs_node_t    *node;
    const int      found = vfs_lookup(fs, NULL, &node) == VFS_OK;

    if (strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0) {
        if (!found) {
            error_page(c, 404, "Not Found", "There is nothing by that name here.");
        } else if (node->type == VFS_DIR) {
            const size_t ul = strlen(url);
            if (strcmp(url, "/") != 0 && target[strlen(target) - 1] != '/') {
                /* Relative links work from inside a folder: with its slash. */
                char loc[VFS_PATH_MAX * 3 + 16], enc[VFS_PATH_MAX * 3];
                url_encode(enc, sizeof(enc), url);
                ksnprintf(loc, sizeof(loc), "Location: %s/\r\n", enc);
                respond(c, 301, "Moved Permanently", "text/plain", "", 0, loc);
            } else {
                (void)ul;
                listing(c, fs, url, node);
            }
        } else {
            char    *data;
            uint64_t len;
            if (vfs_read_file(fs, NULL, &data, &len) != VFS_OK) {
                error_page(c, 500, "Internal Server Error", "The file could not be read.");
                return;
            }
            const char *base = strrchr(fs, '/');
            respond(c, 200, "OK", type_of(base != NULL ? base + 1 : fs), strcmp(method, "HEAD") == 0 ? NULL : data,
                    strcmp(method, "HEAD") == 0 ? 0 : (size_t)len, NULL);
            kfree(data);
        }
        return;
    }
    if (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0) {
        if (clen > BODY_MAX) {
            error_page(c, 413, "Payload Too Large", "That is bigger than 64 MB.");
            return;
        }
        char *body = read_body(c, head + hlen, have - hlen, (size_t)clen);
        if (body == NULL) {
            error_page(c, 400, "Bad Request", "The body did not arrive.");
            return;
        }
        if (strcmp(method, "PUT") == 0) {
            const int r = found && node->type == VFS_DIR ? VFS_EISDIR : vfs_write_file(fs, NULL, body, clen, 0);
            kfree(body);
            persist_sync();
            if (r != VFS_OK) {
                error_page(c, 409, "Conflict", vfs_strerror(r));
            } else {
                respond(c, 201, "Created", "text/plain", "saved\n", 6, NULL);
            }
            return;
        }
        char *b = header(head, "Content-Type", value, sizeof(value)) ? strstr(value, "boundary=") : NULL;
        if (!found || node->type != VFS_DIR || b == NULL) {
            kfree(body);
            error_page(c, 400, "Bad Request", "Uploads go to a folder, as a form's files.");
            return;
        }
        b += 9;
        if (*b == '"') {
            b++;
            char *q = strchr(b, '"');
            if (q != NULL) {
                *q = '\0';
            }
        }
        const int n = save_parts(fs, body, (size_t)clen, b);
        kfree(body);
        persist_sync();
        char loc[VFS_PATH_MAX * 3 + 16], enc[VFS_PATH_MAX * 3];
        url_encode(enc, sizeof(enc), strcmp(url, "/") == 0 ? "/" : url);
        ksnprintf(loc, sizeof(loc), "Location: %s%s\r\n", enc, strcmp(url, "/") == 0 ? "" : "/");
        respond(c, 303, n > 0 ? "See Other" : "See Other", "text/plain", "", 0, loc);
        return;
    }
    error_page(c, 405, "Method Not Allowed", "GET, HEAD, POST and PUT are what this answers.");
}

static void httpd_main(void *arg)
{
    (void)arg;
    serial_printf("[httpd] sharing %s on port %u\n", root, (uint64_t)port);
    while (!stopping) {
        const int c = tcp_accept(listener, 500);
        if (c == NET_ECLOSED) {
            break;
        }
        if (c >= 0) {
            serve_one(c);
            tcp_close(c);
        }
    }
    tcp_unlisten(listener);
    listener = -1;
    running  = 0;
    sched_exit();
}

int httpd_start(const char *folder, uint16_t on_port, char *err, size_t cap)
{
    if (running) {
        ksnprintf(err, cap, "already sharing %s on port %u", root, (unsigned)port);
        return -1;
    }
    vfs_node_t *d;
    if (vfs_lookup(folder, NULL, &d) != VFS_OK || d->type != VFS_DIR) {
        ksnprintf(err, cap, "%s is not a folder", folder);
        return -1;
    }
    ksnprintf(root, sizeof(root), "%s", folder);
    const size_t rl = strlen(root);
    if (rl > 1 && root[rl - 1] == '/') {
        root[rl - 1] = '\0';
    }
    const int l = tcp_listen(on_port);
    if (l < 0) {
        ksnprintf(err, cap, "port %u: %s", (unsigned)on_port, l == NET_EINVAL ? "in use" : net_strerror(l));
        return -1;
    }
    listener = l;
    port     = on_port;
    stopping = 0;
    running  = 1;
    requests = 0;
    if (sched_create("httpd", httpd_main, NULL, SCHED_PRIO_MAIN - 2) < 0) {
        tcp_unlisten(l);
        running = 0;
        ksnprintf(err, cap, "no memory for a task");
        return -1;
    }
    return 0;
}

void httpd_stop(void)
{
    stopping = 1;
}

int httpd_status(char *folder, size_t cap, uint16_t *on_port, uint64_t *served)
{
    if (!running) {
        return 0;
    }
    ksnprintf(folder, cap, "%s", root);
    *on_port = port;
    *served  = requests;
    return 1;
}
