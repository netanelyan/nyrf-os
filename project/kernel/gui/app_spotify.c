/* Spotify Remote: a remote for Spotify Connect, over the Web API.
 *
 * Spotify's audio is protected (Widevine), so nyrf cannot play it. What it
 * can do is what a phone's Spotify does for a speaker: say what to play,
 * where. This window shows what plays on the person's phone, computer or
 * speaker - its cover, title, where it is - and controls it: play and
 * pause, back and on, seek, shuffle, repeat, volume, like; which device
 * plays; Home (what was played lately, the playlists), Search, a playlist's
 * or an album's songs to play from, Liked Songs, and the queue. Controlling
 * playback needs Spotify Premium; the window says so when Spotify does.
 *
 * Signing in needs a browser with JavaScript, which nyrf's has not, so it
 * is done once on any computer by tools/spotify-login.py (the Authorization
 * Code flow with PKCE), which writes ~/.config/spotify: the app's client
 * id and a refresh token - straight onto nyrf's home partition if it finds
 * it, or for pasting into this window's sign-in page. With them nyrf asks
 * accounts.spotify.com for access tokens itself, and keeps the refresh
 * token Spotify rotates to.
 *
 * A task of its own does all the talking: the window's commands, in
 * order, then the player's state again; the state every three seconds
 * besides; the lists a view asks for; the covers rows show, fetched and
 * decoded (jpeg.c) as they are wanted and kept in a small cache. A 401
 * refreshes the token and asks again; a 429 waits as long as Retry-After
 * says; a 403 is Premium; a 404 from the player is no device. Between
 * polls the progress bar runs on by the clock. What plays shows in the
 * top bar, as Music's does, when Music is not playing itself.
 *
 * It looks like nyrf, not like Spotify (DESIGN.md 6): Facet's ink, no
 * green. The deck at the left holds what plays - the cover large in a
 * frame cut at two corners, the song left-aligned under it, a 3 px bar
 * with a chamfered end for where it is, and the controls as diamonds,
 * play the filled one. The library at the right has its views as chips -
 * Home, Search, Liked Songs, Queue - and everything in it as Facet rows.
 * Choosing the device to play on is a sheet that slides over it. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/json.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/png.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

surface_t *jpeg_decode(const uint8_t *data, size_t len, const char **why);

#define CONFIG      NYSH_HOME "/.config/spotify"
#define SIDEBAR_W   232
#define BAR_H       92
#define POLL_MS     3000
#define ITEMS_MAX   60
#define ART_SLOTS   48
#define CMDS        16
#define DEVICES_MAX 12

/* -- what is shown -------------------------------------------------------------------------- */

enum { I_TRACK, I_ALBUM, I_ARTIST, I_PLAYLIST };

typedef struct {
    int      kind;
    char     id[48], uri[80];
    char     name[96], sub[96]; /* the artists, an album's artist, a playlist's owner */
    char     image[200], thumb[200];
    uint32_t dur, count;
    int      section; /* in search results: 0 songs, 1 albums, 2 artists, 3 playlists */
} item_t;

typedef struct {
    int      active;
    int      playing, shuffle, repeat; /* repeat: 0 off, 1 the context, 2 the track */
    uint32_t progress, duration;
    uint64_t at_ms; /* when progress was true */
    char     id[48], uri[80], title[96], artists[96], album[96], art[200], context[96];
    char     device[64], device_name[64], device_type[24];
    int      volume, can_volume, liked;
} state_t;

typedef struct {
    char id[64], name[64], type[24];
    int  active, volume;
} device_t;

enum { V_HOME, V_SEARCH, V_PLAYLIST, V_ALBUM, V_LIKED, V_QUEUE };

typedef struct {
    int    view;
    char   id[48], uri[80], query[96];
    char   title[96], sub[120], image[200];
    item_t items[ITEMS_MAX];
    int    n;
    item_t extra[ITEMS_MAX]; /* Home's playlists */
    int    nextra;
} list_t;

/* What a view asks to be fetched: small, so it is copied, not the list. */
typedef struct {
    int  view;
    char id[48], uri[80], query[96];
} req_t;

/* -- the worker's side --------------------------------------------------------------------------- */

enum {
    C_TOGGLE, C_PLAY, C_PAUSE, C_NEXT, C_PREV, C_SEEK, C_VOLUME, C_SHUFFLE, C_REPEAT, C_LIKE, C_PLAY_CONTEXT,
    C_PLAY_URIS, C_QUEUE, C_TRANSFER, C_DEVICES
};

typedef struct {
    int  kind, arg;
    char a[96], b[96];
    char *uris; /* C_PLAY_URIS: a JSON array, kmalloc'd */
} cmd_t;

enum { E_NONE, E_NET, E_PREMIUM, E_NODEVICE, E_SIGNIN, E_RATE, E_OTHER };

typedef struct {
    char *url;
    surface_t *s;
    int  state; /* 0 empty, 1 wanted, 2 fetching, 3 here, 4 failed */
    uint32_t used;
} art_t;

typedef struct {
    volatile int quit, done, orphan; /* orphan: the window has gone, the worker frees all */
    char         client_id[96], refresh[256], base[160], accounts[160];
    char         token[400];
    uint64_t     token_until;
    /* Asked by the window. */
    cmd_t        cmd[CMDS];
    int          cmd_head, cmd_tail;
    volatile int want_list; /* a view to fetch: list_req below */
    req_t        list_req;
    volatile int want_state;
    /* Told by the worker. */
    state_t      state;
    volatile uint32_t state_gen;
    list_t      *list_out; /* handed over */
    device_t     devices[DEVICES_MAX];
    int          ndevices;
    volatile uint32_t devices_gen;
    int          error;
    char         error_text[200];
    volatile uint32_t error_gen;
    art_t        art[ART_SLOTS];
    volatile uint32_t art_gen;
    uint64_t     wait_until; /* Retry-After */
    volatile uint32_t cmds_done, state_seq; /* the commands carried out; how many the state has seen */
    char         liked_id[48];
    int          liked;
} sp_t;

static void now_error(sp_t *k, int kind, const char *fmt, const char *what)
{
    sched_preempt_disable();
    k->error = kind;
    ksnprintf(k->error_text, sizeof(k->error_text), fmt, what != NULL ? what : "");
    k->error_gen++;
    sched_preempt_enable();
}

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static void nap(int ms)
{
    const uint64_t t = timer_ms_to_ticks((uint64_t)ms);
    sched_sleep(t > 0 ? t : 1);
}

static void url_word(char *out, size_t cap, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t            o     = 0;
    for (; *s != '\0' && o + 4 < cap; s++) {
        const unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
            c == '_' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%', out[o++] = hex[c >> 4], out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
}

/* -- the configuration ------------------------------------------------------------------------- */

static void cfg_value(const char *data, size_t len, const char *key, char *out, size_t cap)
{
    const size_t k = strlen(key);
    for (const char *line = data; line < data + len;) {
        const char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        if ((size_t)(end - line) > k && memcmp(line, key, k) == 0 && line[k] == '=') {
            size_t n = (size_t)(end - line) - k - 1;
            while (n > 0 && (line[k + n] == '\r' || line[k + n] == ' ')) {
                n--;
            }
            n = n < cap - 1 ? n : cap - 1;
            memcpy(out, line + k + 1, n);
            out[n] = '\0';
        }
        line = end + 1;
    }
}

/* 1 if there is a client id and a refresh token. */
static int cfg_load(sp_t *k)
{
    k->client_id[0] = k->refresh[0] = '\0';
    ksnprintf(k->base, sizeof(k->base), "https://api.spotify.com");
    ksnprintf(k->accounts, sizeof(k->accounts), "https://accounts.spotify.com");
    char    *data;
    uint64_t len;
    if (vfs_read_file(CONFIG, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    cfg_value(data, len, "client_id", k->client_id, sizeof(k->client_id));
    cfg_value(data, len, "refresh_token", k->refresh, sizeof(k->refresh));
    cfg_value(data, len, "base", k->base, sizeof(k->base));
    cfg_value(data, len, "accounts", k->accounts, sizeof(k->accounts));
    kfree(data);
    return k->client_id[0] != '\0' && k->refresh[0] != '\0';
}

static void cfg_save(const sp_t *k)
{
    char      text[800];
    const int n = ksnprintf(text, sizeof(text), "client_id=%s\nrefresh_token=%s\n%s%s%s%s%s%s", k->client_id, k->refresh,
                            strcmp(k->base, "https://api.spotify.com") != 0 ? "base=" : "",
                            strcmp(k->base, "https://api.spotify.com") != 0 ? k->base : "",
                            strcmp(k->base, "https://api.spotify.com") != 0 ? "\n" : "",
                            strcmp(k->accounts, "https://accounts.spotify.com") != 0 ? "accounts=" : "",
                            strcmp(k->accounts, "https://accounts.spotify.com") != 0 ? k->accounts : "",
                            strcmp(k->accounts, "https://accounts.spotify.com") != 0 ? "\n" : "");
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(CONFIG, NULL, text, (uint64_t)n, 0);
}

/* -- talking to Spotify --------------------------------------------------------------------------- */

static void jcopy(json_t doc, const char *path, char *out, size_t cap)
{
    json_t v;
    out[0] = '\0';
    if (json_get(doc, path, &v)) {
        json_str(v, out, cap);
    }
}

static int64_t jnum(json_t doc, const char *path)
{
    json_t  v;
    int64_t x;
    return json_get(doc, path, &v) && json_num100(v, &x) ? x / 100 : 0;
}

static int jbool(json_t doc, const char *path)
{
    json_t v;
    return json_get(doc, path, &v) && v.n >= 4 && memcmp(v.p, "true", 4) == 0;
}

/* An access token, from the refresh token: 0, or -1 and the error said. */
static int refresh_token(sp_t *k)
{
    char  form[900], rt[600], id[200], url[200];
    url_word(rt, sizeof(rt), k->refresh);
    url_word(id, sizeof(id), k->client_id);
    ksnprintf(form, sizeof(form), "grant_type=refresh_token&refresh_token=%s&client_id=%s", rt, id);
    ksnprintf(url, sizeof(url), "%s/api/token", k->accounts);
    const http_req_t q = { .method = "POST", .url = url, .body = form, .body_len = strlen(form), .max = 64 * 1024,
                           .timeout_ms = 15000 };
    http_response_t r;
    if (http_send(&q, &r) != 0) {
        now_error(k, E_NET, "Spotify could not be reached: %s", r.error);
        http_free(&r);
        return -1;
    }
    const json_t doc = json_doc(r.body != NULL ? (const char *)r.body : "", r.len);
    if (r.status != 200) {
        char why[120];
        jcopy(doc, "error_description", why, sizeof(why));
        now_error(k, r.status == 400 ? E_SIGNIN : E_OTHER,
                  r.status == 400 ? "Spotify no longer takes nyrf's sign-in (%s): sign in again." : "Spotify's accounts said: %s",
                  why[0] ? why : "refused");
        http_free(&r);
        return -1;
    }
    jcopy(doc, "access_token", k->token, sizeof(k->token));
    const int64_t life = jnum(doc, "expires_in");
    k->token_until     = now_ms() + (uint64_t)(life > 60 ? life - 30 : 60) * 1000;
    char rotated[256];
    jcopy(doc, "refresh_token", rotated, sizeof(rotated));
    if (rotated[0] != '\0' && strcmp(rotated, k->refresh) != 0) {
        /* Spotify may give a new one, and the old one may stop working: kept. */
        ksnprintf(k->refresh, sizeof(k->refresh), "%s", rotated);
        cfg_save(k);
    }
    http_free(&r);
    return k->token[0] != '\0' ? 0 : -1;
}

typedef struct {
    int     status;
    char   *body;
    size_t  len;
} resp_t;

/* A call to the Web API: 0 and the answer (whose body the caller frees),
 * or -1 when nothing usable came. 401 refreshes the token and asks again,
 * 429 waits as Spotify says and asks again. */
static int api(sp_t *k, const char *method, const char *path, const char *json, resp_t *out)
{
    memset(out, 0, sizeof(*out));
    for (int attempt = 0; attempt < 3; attempt++) {
        if (k->quit) {
            return -1; /* the window has gone: no new token to rotate under a new one's feet */
        }
        if (k->token[0] == '\0' || now_ms() >= k->token_until) {
            if (refresh_token(k) != 0) {
                return -1;
            }
        }
        char url[600], headers[520];
        ksnprintf(url, sizeof(url), "%s%s", k->base, path);
        ksnprintf(headers, sizeof(headers), "Authorization: Bearer %s\r\nAccept: application/json\r\n", k->token);
        const http_req_t q = { .method = method, .url = url, .headers = headers, .body = json,
                               .body_len = json != NULL ? strlen(json) : 0,
                               .content_type = json != NULL ? "application/json" : NULL, .max = 2u << 20,
                               .timeout_ms = 15000 };
        http_response_t r;
        if (http_send(&q, &r) != 0) {
            now_error(k, E_NET, "Spotify could not be reached: %s", r.error);
            http_free(&r);
            return -1;
        }
        if (r.status == 401) {
            k->token[0] = '\0';
            http_free(&r);
            continue;
        }
        if (r.status == 429) {
            char ra[16] = "";
            http_header(&r, "Retry-After", ra, sizeof(ra));
            int secs = 0;
            for (const char *p = ra; *p >= '0' && *p <= '9'; p++) {
                secs = secs * 10 + (*p - '0');
            }
            secs = secs < 1 ? 1 : secs > 30 ? 30 : secs;
            http_free(&r);
            char n[8];
            ksnprintf(n, sizeof(n), "%d", secs);
            now_error(k, E_RATE, "Spotify asked nyrf to slow down: trying again in %s seconds.", n);
            k->wait_until = now_ms() + (uint64_t)secs * 1000;
            nap(secs * 1000);
            continue;
        }
        out->status = r.status;
        out->body   = (char *)r.body;
        out->len    = r.len;
        r.body      = NULL;
        http_free(&r);
        if (out->status == 403 || out->status == 404) {
            char reason[48] = "", msg[160] = "";
            if (out->body != NULL) {
                const json_t doc = json_doc(out->body, out->len);
                jcopy(doc, "error.reason", reason, sizeof(reason));
                jcopy(doc, "error.message", msg, sizeof(msg));
            }
            if (out->status == 403 && (strcmp(reason, "PREMIUM_REQUIRED") == 0 || strstr(msg, "Premium") != NULL)) {
                now_error(k, E_PREMIUM, "Controlling playback needs Spotify Premium.%s", "");
            } else if (out->status == 404 && strncmp(path, "/v1/me/player", 13) == 0) {
                now_error(k, E_NODEVICE, "No device is playing Spotify. Open Spotify on your phone, computer or a speaker, then pick it in Devices.%s", "");
            } else if (out->status == 403) {
                now_error(k, E_OTHER, "Spotify refused: %s", msg[0] ? msg : "not allowed");
            }
        } else if (out->status >= 200 && out->status < 300 && k->error != E_NONE && k->error != E_SIGNIN &&
                   (strcmp(method, "GET") != 0 || k->error == E_NET || k->error == E_RATE)) {
            /* A command that worked answers a command's error; any answer the network's. */
            now_error(k, E_NONE, "%s", "");
        }
        return 0;
    }
    return -1;
}

/* The image of a list nearest w pixels wide. */
static void image_near(json_t images, int w, char *out, size_t cap)
{
    const int n  = json_count(images);
    int       bd = 1 << 30;
    out[0]       = '\0';
    for (int i = 0; i < n; i++) {
        char   key[16];
        json_t img;
        ksnprintf(key, sizeof(key), "%d", i);
        if (!json_get(images, key, &img)) {
            continue;
        }
        const int64_t iw = jnum(img, "width");
        const int     d  = iw > 0 ? (int)(iw > w ? iw - w : (w - iw) * 2) : 1 << 20;
        if (d < bd || out[0] == '\0') {
            bd = d;
            jcopy(img, "url", out, cap);
        }
    }
}

static void artists_of(json_t obj, char *out, size_t cap)
{
    json_t arr;
    out[0] = '\0';
    if (!json_get(obj, "artists", &arr)) {
        return;
    }
    const int n = json_count(arr);
    size_t    o = 0;
    for (int i = 0; i < n && i < 3 && o + 4 < cap; i++) {
        char key[24], name[64];
        ksnprintf(key, sizeof(key), "%d.name", i);
        jcopy(arr, key, name, sizeof(name));
        o += (size_t)ksnprintf(out + o, cap - o, "%s%s", i > 0 ? ", " : "", name);
    }
}

static void item_of(json_t o, int kind, item_t *it, const char *album_image)
{
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    jcopy(o, "id", it->id, sizeof(it->id));
    jcopy(o, "uri", it->uri, sizeof(it->uri));
    jcopy(o, "name", it->name, sizeof(it->name));
    json_t imgs;
    if (kind == I_TRACK) {
        artists_of(o, it->sub, sizeof(it->sub));
        it->dur = (uint32_t)jnum(o, "duration_ms");
        if (json_get(o, "album.images", &imgs)) {
            image_near(imgs, 64, it->thumb, sizeof(it->thumb));
            image_near(imgs, 300, it->image, sizeof(it->image));
        } else if (album_image != NULL) {
            ksnprintf(it->thumb, sizeof(it->thumb), "%s", album_image);
        }
        return;
    }
    if (kind == I_ALBUM) {
        artists_of(o, it->sub, sizeof(it->sub));
    } else if (kind == I_PLAYLIST) {
        jcopy(o, "owner.display_name", it->sub, sizeof(it->sub));
        it->count = (uint32_t)jnum(o, "tracks.total");
    } else {
        ksnprintf(it->sub, sizeof(it->sub), "Artist");
    }
    if (json_get(o, "images", &imgs)) {
        image_near(imgs, 300, it->image, sizeof(it->image));
        image_near(imgs, 64, it->thumb, sizeof(it->thumb));
    }
}

/* items.N[.track] of a page of results, into the list. */
static void items_of(json_t arr, const char *inner, int kind, item_t *out, int *n, int max, int section, const char *album_image)
{
    const int count = json_count(arr);
    for (int i = 0; i < count && *n < max; i++) {
        char   key[32];
        json_t o;
        ksnprintf(key, sizeof(key), inner != NULL ? "%d.%s" : "%d", i, inner);
        if (!json_get(arr, key, &o) || (o.n >= 4 && memcmp(o.p, "null", 4) == 0)) {
            continue;
        }
        item_of(o, kind, &out[*n], album_image);
        out[*n].section = section;
        /* The same song twice in what was played lately: once. */
        int dup = 0;
        for (int k = 0; k < *n && kind == I_TRACK && section == 0 && inner != NULL; k++) {
            dup |= strcmp(out[k].id, out[*n].id) == 0;
        }
        if (!dup && out[*n].id[0] != '\0') {
            (*n)++;
        }
    }
}

static void fetch_state(sp_t *k)
{
    resp_t  r;
    state_t s;
    memset(&s, 0, sizeof(s));
    if (api(k, "GET", "/v1/me/player", NULL, &r) != 0) {
        return;
    }
    if (r.status == 200 && r.body != NULL && r.len > 2) {
        const json_t doc = json_doc(r.body, r.len);
        s.active         = 1;
        s.playing        = jbool(doc, "is_playing");
        s.shuffle        = jbool(doc, "shuffle_state");
        char rep[16];
        jcopy(doc, "repeat_state", rep, sizeof(rep));
        s.repeat   = strcmp(rep, "context") == 0 ? 1 : strcmp(rep, "track") == 0 ? 2 : 0;
        s.progress = (uint32_t)jnum(doc, "progress_ms");
        s.at_ms    = now_ms();
        jcopy(doc, "device.id", s.device, sizeof(s.device));
        jcopy(doc, "device.name", s.device_name, sizeof(s.device_name));
        jcopy(doc, "device.type", s.device_type, sizeof(s.device_type));
        s.volume     = (int)jnum(doc, "device.volume_percent");
        json_t sv;
        s.can_volume = !(json_get(doc, "device.supports_volume", &sv) && !jbool(doc, "device.supports_volume"));
        jcopy(doc, "context.uri", s.context, sizeof(s.context));
        json_t item;
        if (json_get(doc, "item", &item) && item.n > 4) {
            jcopy(item, "id", s.id, sizeof(s.id));
            jcopy(item, "uri", s.uri, sizeof(s.uri));
            jcopy(item, "name", s.title, sizeof(s.title));
            jcopy(item, "album.name", s.album, sizeof(s.album));
            artists_of(item, s.artists, sizeof(s.artists));
            s.duration = (uint32_t)jnum(item, "duration_ms");
            json_t imgs;
            if (json_get(item, "album.images", &imgs)) {
                image_near(imgs, 300, s.art, sizeof(s.art));
            }
        }
    }
    kfree(r.body);
    /* Whether it is liked: asked again only when the song changes. */
    if (s.id[0] != '\0' && strcmp(s.id, k->liked_id) != 0) {
        char path[160];
        ksnprintf(path, sizeof(path), "/v1/me/tracks/contains?ids=%s", s.id);
        if (api(k, "GET", path, NULL, &r) == 0 && r.status == 200 && r.body != NULL) {
            k->liked = r.len > 4 && strstr(r.body, "true") != NULL;
            ksnprintf(k->liked_id, sizeof(k->liked_id), "%s", s.id);
        }
        kfree(r.body);
    }
    s.liked = s.id[0] != '\0' && strcmp(s.id, k->liked_id) == 0 && k->liked;
    sched_preempt_disable();
    k->state     = s;
    k->state_seq = k->cmds_done;
    k->state_gen++;
    sched_preempt_enable();
}

static void fetch_devices(sp_t *k)
{
    resp_t r;
    if (api(k, "GET", "/v1/me/player/devices", NULL, &r) != 0) {
        return;
    }
    static device_t d[DEVICES_MAX]; /* one worker: kept off its stack */
    int             n = 0;
    if (r.status == 200 && r.body != NULL) {
        json_t arr;
        if (json_get(json_doc(r.body, r.len), "devices", &arr)) {
            const int count = json_count(arr);
            for (int i = 0; i < count && n < DEVICES_MAX; i++) {
                char   key[8];
                json_t o;
                ksnprintf(key, sizeof(key), "%d", i);
                if (!json_get(arr, key, &o)) {
                    continue;
                }
                jcopy(o, "id", d[n].id, sizeof(d[n].id));
                jcopy(o, "name", d[n].name, sizeof(d[n].name));
                jcopy(o, "type", d[n].type, sizeof(d[n].type));
                d[n].active = jbool(o, "is_active");
                d[n].volume = (int)jnum(o, "volume_percent");
                n += d[n].id[0] != '\0';
            }
        }
    }
    kfree(r.body);
    sched_preempt_disable();
    memcpy(k->devices, d, sizeof(device_t) * (size_t)n);
    k->ndevices = n;
    k->devices_gen++;
    sched_preempt_enable();
}

static void fetch_list(sp_t *k, const req_t *req)
{
    list_t *l = kzalloc(sizeof(list_t));
    if (l == NULL) {
        return;
    }
    l->view = req->view;
    ksnprintf(l->id, sizeof(l->id), "%s", req->id);
    ksnprintf(l->uri, sizeof(l->uri), "%s", req->uri);
    ksnprintf(l->query, sizeof(l->query), "%s", req->query);
    resp_t r;
    char   path[300];
    switch (req->view) {
    case V_HOME:
        if (api(k, "GET", "/v1/me/player/recently-played?limit=30", NULL, &r) == 0 && r.status == 200 && r.body) {
            json_t arr;
            if (json_get(json_doc(r.body, r.len), "items", &arr)) {
                items_of(arr, "track", I_TRACK, l->items, &l->n, 12, 0, NULL);
            }
        }
        kfree(r.body);
        if (api(k, "GET", "/v1/me/playlists?limit=40", NULL, &r) == 0 && r.status == 200 && r.body) {
            json_t arr;
            if (json_get(json_doc(r.body, r.len), "items", &arr)) {
                items_of(arr, NULL, I_PLAYLIST, l->extra, &l->nextra, ITEMS_MAX, 3, NULL);
            }
        }
        kfree(r.body);
        break;
    case V_SEARCH: {
        char q[200];
        url_word(q, sizeof(q), req->query);
        ksnprintf(path, sizeof(path), "/v1/search?q=%s&type=track,album,artist,playlist&limit=8", q);
        if (api(k, "GET", path, NULL, &r) == 0 && r.status == 200 && r.body) {
            const json_t doc = json_doc(r.body, r.len);
            static const char *const keys[] = { "tracks.items", "albums.items", "artists.items", "playlists.items" };
            static const int         kinds[] = { I_TRACK, I_ALBUM, I_ARTIST, I_PLAYLIST };
            for (int s = 0; s < 4; s++) {
                json_t arr;
                if (json_get(doc, keys[s], &arr)) {
                    items_of(arr, NULL, kinds[s], l->items, &l->n, ITEMS_MAX, s, NULL);
                }
            }
        }
        kfree(r.body);
        break;
    }
    case V_PLAYLIST:
        ksnprintf(path, sizeof(path), "/v1/playlists/%s", req->id);
        if (api(k, "GET", path, NULL, &r) == 0 && r.status == 200 && r.body) {
            const json_t doc = json_doc(r.body, r.len);
            jcopy(doc, "name", l->title, sizeof(l->title));
            char owner[64];
            jcopy(doc, "owner.display_name", owner, sizeof(owner));
            ksnprintf(l->sub, sizeof(l->sub), "%s  \xC2\xB7  %ld songs", owner, (long)jnum(doc, "tracks.total"));
            json_t imgs;
            if (json_get(doc, "images", &imgs)) {
                image_near(imgs, 300, l->image, sizeof(l->image));
            }
        }
        kfree(r.body);
        ksnprintf(path, sizeof(path), "/v1/playlists/%s/tracks?limit=50", req->id);
        if (api(k, "GET", path, NULL, &r) == 0 && r.status == 200 && r.body) {
            json_t arr;
            if (json_get(json_doc(r.body, r.len), "items", &arr)) {
                items_of(arr, "track", I_TRACK, l->items, &l->n, ITEMS_MAX, 1, NULL);
            }
        }
        kfree(r.body);
        break;
    case V_ALBUM:
        ksnprintf(path, sizeof(path), "/v1/albums/%s", req->id);
        if (api(k, "GET", path, NULL, &r) == 0 && r.status == 200 && r.body) {
            const json_t doc = json_doc(r.body, r.len);
            jcopy(doc, "name", l->title, sizeof(l->title));
            char who[96];
            artists_of(doc, who, sizeof(who));
            ksnprintf(l->sub, sizeof(l->sub), "%s  \xC2\xB7  %ld songs", who, (long)jnum(doc, "total_tracks"));
            json_t imgs, arr;
            char   thumb[200] = "";
            if (json_get(doc, "images", &imgs)) {
                image_near(imgs, 300, l->image, sizeof(l->image));
                image_near(imgs, 64, thumb, sizeof(thumb));
            }
            if (json_get(doc, "tracks.items", &arr)) {
                items_of(arr, NULL, I_TRACK, l->items, &l->n, ITEMS_MAX, 1, thumb);
            }
        }
        kfree(r.body);
        break;
    case V_LIKED:
        ksnprintf(l->title, sizeof(l->title), "Liked Songs");
        if (api(k, "GET", "/v1/me/tracks?limit=50", NULL, &r) == 0 && r.status == 200 && r.body) {
            const json_t doc = json_doc(r.body, r.len);
            json_t       arr;
            ksnprintf(l->sub, sizeof(l->sub), "%ld songs", (long)jnum(doc, "total"));
            if (json_get(doc, "items", &arr)) {
                items_of(arr, "track", I_TRACK, l->items, &l->n, ITEMS_MAX, 1, NULL);
            }
        }
        kfree(r.body);
        break;
    case V_QUEUE:
        ksnprintf(l->title, sizeof(l->title), "Queue");
        if (api(k, "GET", "/v1/me/player/queue", NULL, &r) == 0 && r.status == 200 && r.body) {
            const json_t doc = json_doc(r.body, r.len);
            json_t       cur, arr;
            if (json_get(doc, "currently_playing", &cur) && cur.n > 4) {
                item_of(cur, I_TRACK, &l->items[0], NULL);
                l->items[0].section = 0;
                l->n                = l->items[0].id[0] != '\0';
            }
            if (json_get(doc, "queue", &arr)) {
                items_of(arr, NULL, I_TRACK, l->items, &l->n, ITEMS_MAX, 1, NULL);
            }
        }
        kfree(r.body);
        break;
    default: break;
    }
    sched_preempt_disable();
    list_t *old = k->list_out;
    k->list_out = l;
    sched_preempt_enable();
    kfree(old);
}

static void run_cmd(sp_t *k, cmd_t *c)
{
    resp_t      r;
    char        path[300], body[400];
    const char *method = "PUT", *json = NULL;
    switch (c->kind) {
    case C_PLAY: ksnprintf(path, sizeof(path), "/v1/me/player/play"); break;
    case C_PAUSE: ksnprintf(path, sizeof(path), "/v1/me/player/pause"); break;
    case C_NEXT: method = "POST", ksnprintf(path, sizeof(path), "/v1/me/player/next"); break;
    case C_PREV: method = "POST", ksnprintf(path, sizeof(path), "/v1/me/player/previous"); break;
    case C_SEEK: ksnprintf(path, sizeof(path), "/v1/me/player/seek?position_ms=%d", c->arg); break;
    case C_VOLUME: ksnprintf(path, sizeof(path), "/v1/me/player/volume?volume_percent=%d", c->arg); break;
    case C_SHUFFLE: ksnprintf(path, sizeof(path), "/v1/me/player/shuffle?state=%s", c->arg ? "true" : "false"); break;
    case C_REPEAT:
        ksnprintf(path, sizeof(path), "/v1/me/player/repeat?state=%s", c->arg == 1 ? "context" : c->arg == 2 ? "track" : "off");
        break;
    case C_LIKE:
        method = c->arg ? "PUT" : "DELETE";
        ksnprintf(path, sizeof(path), "/v1/me/tracks?ids=%s", c->a);
        k->liked_id[0] = '\0'; /* asked again with the state */
        break;
    case C_PLAY_CONTEXT:
        ksnprintf(path, sizeof(path), "/v1/me/player/play");
        if (c->b[0] != '\0') {
            ksnprintf(body, sizeof(body), "{\"context_uri\":\"%s\",\"offset\":{\"uri\":\"%s\"}}", c->a, c->b);
        } else {
            ksnprintf(body, sizeof(body), "{\"context_uri\":\"%s\"}", c->a);
        }
        json = body;
        break;
    case C_PLAY_URIS:
        ksnprintf(path, sizeof(path), "/v1/me/player/play");
        json = c->uris;
        break;
    case C_QUEUE: {
        char u[160];
        url_word(u, sizeof(u), c->a);
        method = "POST";
        ksnprintf(path, sizeof(path), "/v1/me/player/queue?uri=%s", u);
        break;
    }
    case C_TRANSFER:
        ksnprintf(path, sizeof(path), "/v1/me/player");
        ksnprintf(body, sizeof(body), "{\"device_ids\":[\"%s\"],\"play\":true}", c->a);
        json = body;
        break;
    case C_DEVICES: fetch_devices(k); return;
    default: return;
    }
    if (api(k, method, path, json, &r) == 0) {
        if (r.status >= 400 && r.status != 403 && r.status != 404) {
            char msg[160] = "";
            if (r.body != NULL) {
                jcopy(json_doc(r.body, r.len), "error.message", msg, sizeof(msg));
            }
            now_error(k, E_OTHER, "Spotify said: %s", msg[0] ? msg : "no");
        }
        kfree(r.body);
    }
    if (c->kind == C_QUEUE && k->list_req.view == V_QUEUE) {
        k->want_list = 1;
    }
}

static void fetch_art(sp_t *k)
{
    /* The newest wanted first: what is on screen now. */
    int pick = -1;
    sched_preempt_disable();
    for (int i = 0; i < ART_SLOTS; i++) {
        if (k->art[i].state == 1 && (pick < 0 || k->art[i].used > k->art[pick].used)) {
            pick = i;
        }
    }
    char url[200] = "";
    if (pick >= 0) {
        k->art[pick].state = 2;
        ksnprintf(url, sizeof(url), "%s", k->art[pick].url);
    }
    sched_preempt_enable();
    if (pick < 0) {
        return;
    }
    /* A cover is not worth waiting long for: the player's state is. */
    const http_req_t q = { .url = url, .max = 1u << 20, .timeout_ms = 5000 };
    http_response_t  r;
    surface_t       *s = NULL;
    if (http_send(&q, &r) == 0 && r.status == 200 && r.body != NULL && r.len > 4) {
        const char *why;
        s = r.body[0] == 0xFF && r.body[1] == 0xD8 ? jpeg_decode(r.body, r.len, &why) : png_decode(r.body, r.len, &why);
        /* Covers come 640 wide: halved to what is drawn, at most. */
        while (s != NULL && s->w > 320) {
            surface_t *h = gfx_half(s);
            surface_free(s);
            s = h;
        }
    }
    http_free(&r);
    sched_preempt_disable();
    if (k->art[pick].url != NULL && strcmp(k->art[pick].url, url) == 0 && k->art[pick].state == 2) {
        k->art[pick].s     = s;
        k->art[pick].state = s != NULL ? 3 : 4;
        s                  = NULL;
        k->art_gen++;
    }
    sched_preempt_enable();
    surface_free(s);
}

/* Everything the worker and the window shared. */
static void sp_free(sp_t *k)
{
    for (int i = 0; i < ART_SLOTS; i++) {
        surface_free(k->art[i].s);
        kfree(k->art[i].url);
    }
    for (int i = k->cmd_tail; i != k->cmd_head; i = (i + 1) % CMDS) {
        kfree(k->cmd[i].uris);
    }
    kfree(k->list_out);
    kfree(k);
}

static void worker_main(void *arg)
{
    sp_t    *k    = arg;
    uint64_t last = 0;
    net_info_t ni;
    net_info(&ni);
    if (!ni.up) {
        net_wait_up(15000);
    }
    while (!k->quit) {
        cmd_t c;
        int   have = 0;
        sched_preempt_disable();
        if (k->cmd_head != k->cmd_tail) {
            c           = k->cmd[k->cmd_tail];
            k->cmd_tail = (k->cmd_tail + 1) % CMDS;
            have        = 1;
        }
        sched_preempt_enable();
        if (k->error == E_SIGNIN) {
            nap(200);
            continue;
        }
        if (have) {
            run_cmd(k, &c);
            kfree(c.uris);
            k->cmds_done++;
            if (c.kind != C_DEVICES) {
                fetch_state(k);
                last = now_ms();
            }
            continue;
        }
        if (k->want_list) {
            req_t req; /* a list_t would not fit on a task's stack */
            sched_preempt_disable();
            req          = k->list_req;
            k->want_list = 0;
            sched_preempt_enable();
            fetch_list(k, &req);
            continue;
        }
        if (k->want_state || now_ms() - last >= POLL_MS) {
            k->want_state = 0;
            fetch_state(k);
            last = now_ms();
            continue;
        }
        int wanted = 0;
        for (int i = 0; i < ART_SLOTS; i++) {
            wanted |= k->art[i].state == 1;
        }
        if (wanted && now_ms() - last < POLL_MS - 500) {
            fetch_art(k);
            continue;
        }
        nap(40);
    }
    sched_preempt_disable();
    if (k->orphan) {
        sched_preempt_enable();
        sp_free(k);
    } else {
        k->done = 1;
        sched_preempt_enable();
    }
    sched_exit();
}

/* -- the window's side ---------------------------------------------------------------------------------- */

enum {
    H_NONE, H_NAV, H_PLAYLIST, H_PLAY, H_PREV, H_NEXT, H_SHUFFLE, H_REPEAT, H_BAR, H_VOL, H_LIKE, H_DEVICES, H_ROW,
    H_CARD, H_BIGPLAY, H_FIELD, H_SAVE, H_DEV, H_SEARCH, H_BACK, H_BANNER, H_SCRIM, H_SHEET, H_SHEET_X, H_DEVROW
};

typedef struct {
    rect_t r;
    int    kind, index;
} hit_t;

typedef struct {
    sp_t       *k;
    int         signed_in;
    state_t     st;
    uint32_t    st_gen, err_gen, dev_gen;
    list_t     *list;   /* the view's, as it came */
    list_t     *home;   /* Home's, kept for the playlists down the side */
    int         view;
    char        view_id[48], view_uri[80];
    int         scroll, content_h;
    textfield_t query, f_client, f_refresh;
    int         focus;  /* 1 search, 2 client id, 3 refresh token */
    int         drag, drag_val;
    hit_t       hits[160];
    int         nhits, hover, hover_i;
    int         error;
    char        error_text[200];
    char        status[160];
    uint64_t    status_ms;
    uint32_t    art_clock;
    int         want_devices_menu;
    int         sheet; /* the devices' sheet is open */
    uint32_t    pushed; /* commands asked for */
} sw_t;

static window_t *spotify_win;

static sw_t *W(const window_t *w)
{
    return (sw_t *)w->priv;
}

static void hit_add(sw_t *s, rect_t r, int kind, int index)
{
    if (s->nhits < (int)(sizeof(s->hits) / sizeof(s->hits[0]))) {
        s->hits[s->nhits++] = (hit_t){ r, kind, index };
    }
}

static int is_hover(const sw_t *s, int kind, int index)
{
    return s->hover == kind && s->hover_i == index;
}

static void push(sw_t *s, int kind, int arg, const char *a, const char *b, char *uris)
{
    sp_t *k = s->k;
    if (k == NULL) {
        kfree(uris);
        return;
    }
    sched_preempt_disable();
    const int next = (k->cmd_head + 1) % CMDS;
    if (next != k->cmd_tail) {
        cmd_t *c = &k->cmd[k->cmd_head];
        c->kind  = kind;
        c->arg   = arg;
        ksnprintf(c->a, sizeof(c->a), "%s", a != NULL ? a : "");
        ksnprintf(c->b, sizeof(c->b), "%s", b != NULL ? b : "");
        c->uris     = uris;
        k->cmd_head = next;
        uris        = NULL;
        s->pushed++;
    }
    sched_preempt_enable();
    kfree(uris);
}

static void want_view(window_t *w, int view, const char *id, const char *uri, const char *query)
{
    sw_t *s = W(w);
    s->view = view;
    ksnprintf(s->view_id, sizeof(s->view_id), "%s", id != NULL ? id : "");
    ksnprintf(s->view_uri, sizeof(s->view_uri), "%s", uri != NULL ? uri : "");
    s->scroll = 0;
    if (s->k == NULL) {
        return;
    }
    sched_preempt_disable();
    memset(&s->k->list_req, 0, sizeof(s->k->list_req));
    s->k->list_req.view = view;
    ksnprintf(s->k->list_req.id, sizeof(s->k->list_req.id), "%s", s->view_id);
    ksnprintf(s->k->list_req.uri, sizeof(s->k->list_req.uri), "%s", s->view_uri);
    ksnprintf(s->k->list_req.query, sizeof(s->k->list_req.query), "%s", query != NULL ? query : "");
    s->k->want_list = 1;
    sched_preempt_enable();
    gui_redraw(w);
}

/* A cover, as far as it has come: the surface, or NULL while it comes. */
static const surface_t *art(sw_t *s, const char *url)
{
    sp_t *k = s->k;
    if (k == NULL || url == NULL || url[0] == '\0') {
        return NULL;
    }
    const surface_t *out  = NULL;
    int              free_slot = -1, oldest = 0;
    sched_preempt_disable();
    for (int i = 0; i < ART_SLOTS; i++) {
        art_t *a = &k->art[i];
        if (a->url != NULL && strcmp(a->url, url) == 0) {
            a->used = ++s->art_clock;
            out     = a->state == 3 ? a->s : NULL;
            if (a->state == 4) {
                out = NULL;
            }
            sched_preempt_enable();
            return out;
        }
        if (a->url == NULL && free_slot < 0) {
            free_slot = i;
        }
        if (a->state != 2 && a->used < k->art[oldest].used) {
            oldest = i;
        }
    }
    /* Not asked for yet: into a free slot, or the one least lately shown. */
    const int slot = free_slot >= 0 ? free_slot : oldest;
    art_t    *a    = &k->art[slot];
    if (a->state == 2) {
        sched_preempt_enable();
        return NULL;
    }
    surface_t *old_s   = a->s;
    char      *old_url = a->url;
    a->url             = kmalloc(strlen(url) + 1);
    if (a->url != NULL) {
        memcpy(a->url, url, strlen(url) + 1);
    }
    a->s     = NULL;
    a->state = a->url != NULL ? 1 : 0;
    a->used  = ++s->art_clock;
    sched_preempt_enable();
    surface_free(old_s);
    kfree(old_url);
    return NULL;
}

/* A cover in r, or a block of colour from the name while it comes. */
static void mmss(char *out, size_t cap, uint32_t ms)
{
    ksnprintf(out, cap, "%u:%02u", ms / 60000, ms / 1000 % 60);
}

/* Where the song is now: as last read, and the clock since, while it plays. */
static uint32_t position(const sw_t *s)
{
    uint64_t p = s->st.progress;
    if (s->st.playing) {
        p += now_ms() - s->st.at_ms;
    }
    return (uint32_t)(p > s->st.duration && s->st.duration > 0 ? s->st.duration : p);
}

/* -- drawing: glyphs ------------------------------------------------------------------------------------ */

static int32_t segs[512][4];

static void tri(path_t *p, int x0, int y0, int x1, int y1, int x2, int y2)
{
    path_move(p, FX(x0), FX(y0));
    path_line(p, FX(x1), FX(y1));
    path_line(p, FX(x2), FX(y2));
    path_close(p);
}

static void glyph_play(canvas_t *c, int cx, int cy, int playing, uint32_t color, int size)
{
    path_t p;
    path_init(&p, segs, 512);
    const int k = size;
    if (playing) {
        path_rrect(&p, FX(cx - k * 7 / 10), FX(cy - k), FX(k / 2), FX(2 * k), 100);
        path_rrect(&p, FX(cx + k / 5), FX(cy - k), FX(k / 2), FX(2 * k), 100);
    } else {
        tri(&p, cx - k * 6 / 10, cy - k, cx + k, cy, cx - k * 6 / 10, cy + k);
    }
    path_fill(c, &p, color);
}

static void glyph_skip(canvas_t *c, int cx, int cy, int dir, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    if (dir > 0) {
        tri(&p, cx - 6, cy - 7, cx + 4, cy, cx - 6, cy + 7);
        path_rrect(&p, FX(cx + 4), FX(cy - 7), FX(2), FX(14), 0);
    } else {
        tri(&p, cx + 6, cy - 7, cx - 4, cy, cx + 6, cy + 7);
        path_rrect(&p, FX(cx - 6), FX(cy - 7), FX(2), FX(14), 0);
    }
    path_fill(c, &p, color);
}

static void glyph_shuffle(canvas_t *c, int cx, int cy, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    path_stroke(&p, FX(cx - 8), FX(cy - 5), FX(cx + 5), FX(cy + 5), 380);
    path_stroke(&p, FX(cx - 8), FX(cy + 5), FX(cx + 5), FX(cy - 5), 380);
    tri(&p, cx + 4, cy - 9, cx + 9, cy - 5, cx + 4, cy - 1);
    tri(&p, cx + 4, cy + 1, cx + 9, cy + 5, cx + 4, cy + 9);
    path_fill(c, &p, color);
}

static void glyph_repeat(canvas_t *c, int cx, int cy, int one, uint32_t color)
{
    gfx_rrect_stroke(c, cx - 9, cy - 6, 18, 12, 5, color);
    gfx_rrect_stroke(c, cx - 8, cy - 5, 16, 10, 4, color);
    path_t p;
    path_init(&p, segs, 512);
    tri(&p, cx + 1, cy - 10, cx + 6, cy - 6, cx + 1, cy - 2);
    path_fill(c, &p, color);
    if (one) {
        text_draw_centered(c, face_bold, 8, cx, cy + 3, color, "1");
    }
}

static void glyph_speaker(canvas_t *c, int x, int cy, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    path_rrect(&p, FX(x), FX(cy - 3), FX(5), FX(7), FX(1));
    tri(&p, x + 3, cy - 1, x + 11, cy - 8, x + 11, cy + 9);
    path_fill(c, &p, color);
}

/* -- drawing: Facet's pieces ------------------------------------------------------------------------------- */

#define ON_ACCENT (ui_light ? UI_TEXT : UI_GLASS) /* a glyph on a facet fill */

/* A cover in a chamfered frame: the picture, its corners cut by painting
 * the panel's own ink over them, and a one-pixel edge. With no picture yet,
 * a quiet tile tinted from the name, with an outlined diamond. */
static void framed(canvas_t *c, sw_t *s, const char *url, const char *name, rect_t r, int cut, uint32_t bg)
{
    const surface_t *a = art(s, url);
    if (a != NULL) {
        gfx_blit_scaled(c, r, a, rect_make(0, 0, a->w, a->h), 255);
        path_t p;
        path_init(&p, segs, 512);
        tri(&p, r.x, r.y, r.x + cut, r.y, r.x, r.y + cut);
        tri(&p, r.x + r.w, r.y, r.x + r.w, r.y + cut, r.x + r.w - cut, r.y);
        tri(&p, r.x, r.y + r.h, r.x, r.y + r.h - cut, r.x + cut, r.y + r.h);
        tri(&p, r.x + r.w, r.y + r.h, r.x + r.w - cut, r.y + r.h, r.x + r.w, r.y + r.h - cut);
        path_fill(c, &p, GFX_RGB(bg));
    } else {
        uint32_t h = 2166136261u;
        for (const char *q = name; *q != '\0'; q++) {
            h = (h ^ (uint8_t)*q) * 16777619u;
        }
        const uint32_t hues[] = { ui_accent, UI_FACET2, UI_AMBER, UI_LEAF, UI_EMBER };
        gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(UI_CARD));
        gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, gfx_rgba(hues[h % 5], 46));
        if (r.w >= 24) {
            gfx_diamond_stroke(c, r.x + r.w / 2, r.y + r.h / 2, r.w / 6, gfx_rgba(hues[h % 5], 200));
        }
    }
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(UI_LINE));
}

/* A transport control: a diamond, filled or outlined, its glyph inside. */
static void control(canvas_t *c, int cx, int cy, int r, int filled, int hover, int on)
{
    if (filled) {
        gfx_diamond(c, cx, cy, r, hover ? gfx_lerp(GFX_RGB(ui_accent), GFX_RGB(UI_TEXT), 40) : GFX_RGB(ui_accent));
    } else {
        if (hover || on) {
            gfx_diamond(c, cx, cy, r, on ? gfx_rgba(ui_accent, 50) : GFX_RGB(UI_HOVER));
        }
        gfx_diamond_stroke(c, cx, cy, r, GFX_RGB(on ? ui_accent : hover ? UI_TEXT2 : UI_TEXT3));
    }
}

/* A 3 px bar filled f of 1000, its filled end cut at 45 degrees; a small
 * diamond marks the end while it is being moved. */
static void thin_bar(canvas_t *c, rect_t r, int f, int lit)
{
    const int cy = r.y + r.h / 2;
    f            = f < 0 ? 0 : f > 1000 ? 1000 : f;
    gfx_fill(c, r.x, cy - 1, r.w, 3, GFX_RGB(UI_LINE));
    const int fw = r.w * f / 1000;
    if (fw > 0) {
        gfx_chamfer(c, r.x, cy - 1, fw + 2, 3, 2, CORNER_TR | CORNER_BR, GFX_RGB(lit ? ui_accent : UI_TEXT2));
    }
    if (lit) {
        gfx_diamond(c, r.x + fw, cy, 5, GFX_RGB(ui_accent));
    }
}

/* -- drawing: the deck (what plays, and the controls) ------------------------------------------------------ */

#define DECK_W   400
#define LIB_TOP  64
#define SHEET_W  360

static int deck_w(const window_t *w)
{
    return w->content->w >= 960 ? DECK_W : 340;
}

static void draw_deck(window_t *w, canvas_t *c, sw_t *s)
{
    const int dw = deck_w(w), ch = w->content->h;
    gfx_fill(c, 0, 0, dw, ch, GFX_RGB(UI_BAR));
    gfx_fill(c, dw - 1, 0, 1, ch, GFX_RGB(UI_LINE));
    const state_t *st = &s->st;
    const int      x  = 32, cwid = dw - 64;
    /* Where it plays: a chip at the top that opens the device sheet. */
    const rect_t dv = rect_make(x, 20, cwid, 32);
    gfx_chamfer(c, dv.x, dv.y, dv.w, dv.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(is_hover(s, H_DEVICES, 0) ? UI_HOVER : UI_CARD));
    gfx_chamfer_stroke(c, dv.x, dv.y, dv.w, dv.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_LINE));
    if (st->active) {
        gfx_diamond(c, dv.x + 16, dv.y + 16, 4, GFX_RGB(ui_accent));
    } else {
        gfx_diamond_stroke(c, dv.x + 16, dv.y + 16, 4, GFX_RGB(UI_TEXT3));
    }
    char line[96];
    if (st->active && st->device_name[0] != '\0') {
        ksnprintf(line, sizeof(line), "Playing on %s", st->device_name);
    } else {
        ksnprintf(line, sizeof(line), "No device playing: choose one");
    }
    text_draw_ex(c, face_regular, 12, dv.x + 30, dv.y + 20, GFX_RGB(st->active ? UI_TEXT : UI_TEXT2), line, 0, dv.w - 60);
    text_draw_right(c, face_regular, 12, dv.x + dv.w - 12, dv.y + 20, GFX_RGB(UI_TEXT3), "Devices");
    hit_add(s, dv, H_DEVICES, 0);

    /* The cover, large, in a frame cut at two corners like a window's. */
    int side = ch - 68 - 260;
    side     = side > cwid ? cwid : side < 120 ? 120 : side;
    const rect_t cr = rect_make(x, 68, side, side);
    if (st->active && st->title[0] != '\0') {
        framed(c, s, st->art, st->album, cr, FACET_WINDOW, UI_BAR);
    } else {
        gfx_chamfer(c, cr.x, cr.y, cr.w, cr.h, FACET_WINDOW, CORNERS_ALL, GFX_RGB(UI_CARD));
        gfx_chamfer_stroke(c, cr.x, cr.y, cr.w, cr.h, FACET_WINDOW, CORNERS_ALL, GFX_RGB(UI_LINE));
        gfx_diamond_stroke(c, cr.x + cr.w / 2, cr.y + cr.h / 2, cr.w / 6, GFX_RGB(UI_TEXT3));
        gfx_diamond_stroke(c, cr.x + cr.w / 2, cr.y + cr.h / 2, cr.w / 6 - 8, GFX_RGB(UI_TEXT3));
    }
    int y = cr.y + cr.h + 34;
    /* The song, left-aligned under it; saving it is the diamond at the right. */
    if (st->active && st->title[0] != '\0') {
        text_draw_ex(c, face_bold, 20, x, y, GFX_RGB(UI_TEXT), st->title, 0, cwid - 40);
        text_draw_ex(c, face_regular, 14, x, y + 24, GFX_RGB(UI_TEXT2), st->artists, 0, cwid - 40);
        const int lx = x + cwid - 12, ly = y - 6;
        control(c, lx, ly, 11, 0, is_hover(s, H_LIKE, 0), st->liked);
        if (st->liked) {
            gfx_diamond(c, lx, ly, 5, GFX_RGB(ui_accent));
        } else {
            ui_glyph(c, GLYPH_PLUS, lx, ly, 9, GFX_RGB(is_hover(s, H_LIKE, 0) ? UI_TEXT : UI_TEXT3));
        }
        hit_add(s, rect_make(lx - 14, ly - 14, 28, 28), H_LIKE, 0);
    } else {
        text_draw(c, face_bold, 20, x, y, GFX_RGB(UI_TEXT2), st->active ? "Nothing playing" : "No device playing");
        text_draw_ex(c, face_regular, 13, x, y + 24, GFX_RGB(UI_TEXT3), "Open Spotify on a phone, a computer or a speaker",
                     0, cwid);
    }
    y += 50;
    /* Where in the song. */
    const rect_t   bar = rect_make(x, y, cwid, 14);
    const uint32_t pos = s->drag == 1 ? (uint32_t)((uint64_t)s->drag_val * st->duration / 1000) : position(s);
    const int      f   = st->duration > 0 ? (int)((uint64_t)pos * 1000 / st->duration) : 0;
    thin_bar(c, bar, f, is_hover(s, H_BAR, 0) || s->drag == 1);
    hit_add(s, bar, H_BAR, 0);
    char a[16], b[16];
    mmss(a, sizeof(a), pos);
    mmss(b, sizeof(b), st->duration);
    text_draw_ex(c, face_regular, 11, x, y + 30, GFX_RGB(UI_TEXT3), a, TEXT_TABULAR, 0);
    text_draw_right(c, face_regular, 11, x + cwid, y + 30, GFX_RGB(UI_TEXT3), b);
    /* The controls, as diamonds; play is the filled one. */
    const int cy = y + 74, mx = x + cwid / 2;
    control(c, mx - 132, cy, 13, 0, is_hover(s, H_SHUFFLE, 0), st->shuffle);
    glyph_shuffle(c, mx - 132, cy, GFX_RGB(st->shuffle ? ui_accent : UI_TEXT2));
    hit_add(s, rect_make(mx - 148, cy - 16, 32, 32), H_SHUFFLE, 0);
    control(c, mx - 70, cy, 19, 0, is_hover(s, H_PREV, 0), 0);
    glyph_skip(c, mx - 70, cy, -1, GFX_RGB(UI_TEXT));
    hit_add(s, rect_make(mx - 90, cy - 20, 40, 40), H_PREV, 0);
    control(c, mx, cy, 30, 1, is_hover(s, H_PLAY, 0), 0);
    glyph_play(c, mx + (st->playing ? 0 : 2), cy, st->playing, GFX_RGB(ON_ACCENT), 8);
    hit_add(s, rect_make(mx - 30, cy - 30, 60, 60), H_PLAY, 0);
    control(c, mx + 70, cy, 19, 0, is_hover(s, H_NEXT, 0), 0);
    glyph_skip(c, mx + 70, cy, 1, GFX_RGB(UI_TEXT));
    hit_add(s, rect_make(mx + 50, cy - 20, 40, 40), H_NEXT, 0);
    control(c, mx + 132, cy, 13, 0, is_hover(s, H_REPEAT, 0), st->repeat != 0);
    glyph_repeat(c, mx + 132, cy, st->repeat == 2, GFX_RGB(st->repeat ? ui_accent : UI_TEXT2));
    hit_add(s, rect_make(mx + 116, cy - 16, 32, 32), H_REPEAT, 0);
    /* How loud. */
    const int    vy  = cy + 58;
    const rect_t vol = rect_make(x + 28, vy - 7, cwid - 28 - 44, 14);
    const int    v   = s->drag == 2 ? s->drag_val / 10 : st->volume;
    glyph_speaker(c, x, vy, GFX_RGB(UI_TEXT2));
    thin_bar(c, vol, v * 10, is_hover(s, H_VOL, 0) || s->drag == 2);
    hit_add(s, vol, H_VOL, 0);
    char vv[8];
    ksnprintf(vv, sizeof(vv), "%d", v);
    text_draw_right(c, face_regular, 11, x + cwid, vy + 4, GFX_RGB(UI_TEXT3), vv);
}

/* -- drawing: the library (Home, Search, a playlist's songs, the queue) ------------------------------------- */

static const char *const nav[] = { "Home", "Search", "Liked Songs", "Queue" };
static const int         nav_view[] = { V_HOME, V_SEARCH, V_LIKED, V_QUEUE };

/* The library's views as chips across its top (DESIGN.md: tabs are chips). */
static void draw_chips(window_t *w, canvas_t *c, sw_t *s)
{
    const int lx = deck_w(w), cw = w->content->w;
    gfx_fill(c, lx, 0, cw - lx, LIB_TOP, GFX_RGB(UI_WINDOW));
    if (s->scroll > 0) {
        gfx_fill(c, lx, LIB_TOP - 1, cw - lx, 1, GFX_RGB(UI_LINE));
    }
    int x = lx + 28;
    for (int i = 0; i < 4; i++) {
        const int    tw = text_width(face_regular, 13, nav[i]) + 28;
        const rect_t r  = rect_make(x, 18, tw, 30);
        const int    on = s->view == nav_view[i] || (i == 0 && (s->view == V_PLAYLIST || s->view == V_ALBUM));
        gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(is_hover(s, H_NAV, i) ? UI_HOVER : UI_CARD));
        if (on) {
            gfx_fill(c, r.x + FACET_CHIP, r.y + r.h - 2, r.w - 2 * FACET_CHIP, 2, GFX_RGB(ui_accent));
        }
        text_draw(c, on ? face_bold : face_regular, 13, r.x + 14, r.y + 20, GFX_RGB(on ? ui_accent : UI_TEXT2), nav[i]);
        hit_add(s, r, H_NAV, i);
        x += tw + 8;
    }
}

/* A row of a list: a song (playing it marks it with the accent diamond),
 * or an album, an artist or a playlist to open. */
static void row(canvas_t *c, sw_t *s, const item_t *it, int kind, int index, int num, int x, int y, int w)
{
    const int hov = is_hover(s, kind, index), now = s->st.active && strcmp(it->id, s->st.id) == 0;
    if (hov) {
        gfx_chamfer(c, x - 10, y, w + 20, 48, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
    }
    if (now) {
        gfx_fill(c, x - 10, y + FACET_BUTTON, 3, 48 - 2 * FACET_BUTTON, GFX_RGB(ui_accent));
    }
    const int song = it->kind == I_TRACK;
    if (song) {
        if (now) {
            if (s->st.playing) {
                gfx_diamond(c, x + 14, y + 24, 5, GFX_RGB(ui_accent));
            } else {
                gfx_diamond_stroke(c, x + 14, y + 24, 5, GFX_RGB(ui_accent));
            }
        } else if (hov) {
            glyph_play(c, x + 14, y + 24, 0, GFX_RGB(UI_TEXT), 5);
        } else {
            char n[16];
            ksnprintf(n, sizeof(n), "%d", num);
            text_draw_right(c, face_regular, 12, x + 22, y + 28, GFX_RGB(UI_TEXT3), n);
        }
    } else {
        gfx_diamond_stroke(c, x + 14, y + 24, 4, GFX_RGB(hov ? ui_accent : UI_TEXT3));
    }
    framed(c, s, it->thumb[0] ? it->thumb : it->image, it->name, rect_make(x + 34, y + 6, 36, 36),
           it->kind == I_ARTIST ? 12 : 4, hov ? UI_CARD : UI_WINDOW);
    char sub[120];
    if (it->kind == I_PLAYLIST) {
        ksnprintf(sub, sizeof(sub), "Playlist  \xC2\xB7  %s", it->sub[0] ? it->sub : "yours");
    } else if (it->kind == I_ALBUM) {
        ksnprintf(sub, sizeof(sub), "Album  \xC2\xB7  %s", it->sub);
    } else if (it->kind == I_ARTIST) {
        ksnprintf(sub, sizeof(sub), "Artist");
    } else {
        ksnprintf(sub, sizeof(sub), "%s", it->sub);
    }
    const int nw = w - 84 - 64;
    text_draw_ex(c, now ? face_bold : face_regular, 14, x + 82, y + 22, GFX_RGB(now ? ui_accent : UI_TEXT), it->name, 0, nw);
    text_draw_ex(c, face_regular, 12, x + 82, y + 39, GFX_RGB(UI_TEXT3), sub, 0, nw);
    if (song) {
        char d[16];
        mmss(d, sizeof(d), it->dur);
        text_draw_right(c, face_regular, 12, x + w, y + 28, GFX_RGB(UI_TEXT3), d);
    } else {
        ui_glyph(c, GLYPH_CHEVRON, x + w - 6, y + 24, 10, GFX_RGB(UI_TEXT3));
    }
    hit_add(s, rect_make(x - 10, y, w + 20, 48), kind, index);
}

static int rows_of(canvas_t *c, sw_t *s, const item_t *items, int n, int kind, int base, int x, int y, int w)
{
    for (int i = 0; i < n; i++) {
        row(c, s, &items[i], kind, base + i, i + 1, x, y + i * 50, w);
    }
    return n * 50;
}

/* A heading inside the library: a small diamond and small capitals. */
static int heading(canvas_t *c, int x, int y, const char *title)
{
    char up[48];
    int  k = 0;
    for (; title[k] != '\0' && k < (int)sizeof(up) - 1; k++) {
        up[k] = title[k] >= 'a' && title[k] <= 'z' ? (char)(title[k] - 32) : title[k];
    }
    up[k] = '\0';
    gfx_diamond(c, x + 3, y + 13, 3, GFX_RGB(ui_accent));
    text_draw(c, face_bold, 11, x + 14, y + 17, GFX_RGB(UI_TEXT2), up);
    return 32;
}

static void draw_banner(canvas_t *c, sw_t *s, int x, int y, int w)
{
    const uint32_t tint = s->error == E_PREMIUM ? UI_AMBER : s->error == E_NODEVICE ? ui_accent : UI_EMBER;
    gfx_chamfer(c, x, y, w, 52, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_BAR));
    gfx_chamfer_stroke(c, x, y, w, 52, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
    gfx_fill(c, x + 1, y + FACET_CARD, 2, 52 - 2 * FACET_CARD, GFX_RGB(tint));
    gfx_diamond(c, x + 22, y + 26, 4, GFX_RGB(tint));
    text_draw_ex(c, face_regular, 13, x + 36, y + 31, GFX_RGB(UI_TEXT), s->error_text, 0,
                 w - (s->error == E_NODEVICE ? 160 : 52));
    if (s->error == E_NODEVICE) {
        const rect_t b = rect_make(x + w - 120, y + 10, 104, 32);
        ui_button(c, b, "Devices", 1, is_hover(s, H_BANNER, 0));
        hit_add(s, b, H_BANNER, 0);
    }
}

static void draw_library(window_t *w, canvas_t *c, sw_t *s)
{
    const int cw = w->content->w, ch = w->content->h, lx = deck_w(w);
    const int x0 = lx + 38, pw = cw - lx - 76;
    canvas_t  mc = canvas_sub(c, lx, LIB_TOP, cw - lx, ch - LIB_TOP);
    mc.ox -= lx;
    mc.oy -= LIB_TOP;
    int y = LIB_TOP + 12 - s->scroll;
    const list_t *l = s->list != NULL && s->list->view == s->view ? s->list : NULL;
    if (s->error != E_NONE && s->error != E_SIGNIN) {
        draw_banner(&mc, s, x0 - 10, y, pw + 20);
        y += 68;
    } else if (!s->st.active && s->st_gen > 0) {
        s->error = E_NODEVICE;
        ksnprintf(s->error_text, sizeof(s->error_text),
                  "Nothing is playing on any device. Open Spotify on your phone, computer or a speaker, then pick it here.");
        draw_banner(&mc, s, x0 - 10, y, pw + 20);
        s->error = E_NONE;
        y += 68;
    }
    if (s->view == V_SEARCH) {
        const rect_t f = rect_make(x0 - 10, y, pw + 20 < 440 ? pw + 20 : 440, 34);
        gfx_chamfer(&mc, f.x, f.y, f.w, f.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_FIELD));
        gfx_chamfer_stroke(&mc, f.x, f.y, f.w, f.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(s->focus == 1 ? ui_accent : UI_LINE));
        if (s->focus == 1) {
            gfx_fill(&mc, f.x + 1, f.y + FACET_BUTTON, 2, f.h - 2 * FACET_BUTTON, GFX_RGB(ui_accent));
        }
        tf_draw(&mc, &s->query, rect_make(f.x + 14, f.y, f.w - 28, f.h), "Songs, albums, artists, playlists",
                s->focus == 1 && gui_focused(w));
        hit_add(s, f, H_SEARCH, 0);
        y += 54;
        if (l == NULL || l->query[0] == '\0') {
            text_draw(&mc, face_regular, 13, x0, y + 10, GFX_RGB(UI_TEXT3),
                      s->list != NULL && s->view == V_SEARCH && tf_text(&s->query)[0] ? "Searching\xE2\x80\xA6" : "Type, then Enter.");
        } else {
            static const char *const titles[] = { "Songs", "Albums", "Artists", "Playlists" };
            for (int sec = 0; sec < 4; sec++) {
                int first = -1, n = 0;
                for (int i = 0; i < l->n; i++) {
                    if (l->items[i].section == sec) {
                        first = first < 0 ? i : first;
                        n++;
                    }
                }
                if (n == 0) {
                    continue;
                }
                y += heading(&mc, x0, y, titles[sec]);
                y += rows_of(&mc, s, &l->items[first], sec == 0 && n > 6 ? 6 : n, sec == 0 ? H_ROW : H_CARD, first,
                             x0, y, pw) + 16;
            }
            if (l->n == 0) {
                text_draw(&mc, face_regular, 13, x0, y + 10, GFX_RGB(UI_TEXT3), "Nothing found.");
            }
        }
    } else if (s->view == V_HOME) {
        if (l != NULL && l->n > 0) {
            y += heading(&mc, x0, y, "Played lately");
            y += rows_of(&mc, s, l->items, l->n < 8 ? l->n : 8, H_CARD, 0, x0, y, pw) + 16;
        }
        if (l != NULL && l->nextra > 0) {
            y += heading(&mc, x0, y, "Your playlists");
            y += rows_of(&mc, s, l->extra, l->nextra, H_CARD, 1000, x0, y, pw);
        }
        if (l == NULL) {
            text_draw(&mc, face_regular, 13, x0, y + 10, GFX_RGB(UI_TEXT3), "Fetching your music\xE2\x80\xA6");
        }
    } else {
        /* A list of songs under a header: a playlist, an album, Liked Songs, the queue. */
        if (s->view != V_QUEUE) {
            const rect_t cr = rect_make(x0, y, 112, 112);
            if (s->view == V_LIKED) {
                gfx_chamfer(&mc, cr.x, cr.y, cr.w, cr.h, FACET_CARD, CORNERS_ALL, gfx_rgba(ui_accent, 60));
                gfx_chamfer_stroke(&mc, cr.x, cr.y, cr.w, cr.h, FACET_CARD, CORNERS_ALL, GFX_RGB(ui_accent));
                gfx_diamond(&mc, cr.x + 56, cr.y + 56, 22, GFX_RGB(ui_accent));
            } else if (l != NULL) {
                framed(&mc, s, l->image, l->title, cr, FACET_CARD, UI_WINDOW);
            }
            const int tx = x0 + 136;
            text_draw(&mc, face_bold, 11, tx, y + 24, GFX_RGB(UI_TEXT3),
                      s->view == V_ALBUM ? "ALBUM" : s->view == V_LIKED ? "SAVED IN YOUR LIBRARY" : "PLAYLIST");
            text_draw_ex(&mc, face_bold, 24, tx, y + 56, GFX_RGB(UI_TEXT), s->view == V_LIKED ? "Liked Songs" : l != NULL ? l->title : "",
                         0, pw - 136);
            text_draw_ex(&mc, face_regular, 13, tx, y + 78, GFX_RGB(UI_TEXT2), l != NULL ? l->sub : "", 0, pw - 136);
            const int pcx = tx + 16, pcy = y + 100;
            control(&mc, pcx, pcy, 14, 1, is_hover(s, H_BIGPLAY, 0), 0);
            glyph_play(&mc, pcx + 1, pcy, 0, GFX_RGB(ON_ACCENT), 5);
            text_draw(&mc, face_bold, 13, pcx + 22, pcy + 5, GFX_RGB(is_hover(s, H_BIGPLAY, 0) ? ui_accent : UI_TEXT), "Play");
            hit_add(s, rect_make(pcx - 16, pcy - 16, 90, 32), H_BIGPLAY, 0);
            y += 112 + 24;
        } else {
            text_draw(&mc, face_bold, 20, x0, y + 24, GFX_RGB(UI_TEXT), "Queue");
            y += 44;
        }
        if (l == NULL) {
            text_draw(&mc, face_regular, 13, x0, y + 10, GFX_RGB(UI_TEXT3), "Fetching\xE2\x80\xA6");
        } else {
            int num = 1;
            for (int i = 0; i < l->n; i++) {
                if (s->view == V_QUEUE && (i == 0 || (i == 1 && l->items[0].section == 0))) {
                    y += heading(&mc, x0, y, i == 0 && l->items[0].section == 0 ? "Now playing" : "Next up");
                    num = 1; /* the queue counts from what comes next */
                }
                if (y > -60 && y < ch + 60) {
                    row(&mc, s, &l->items[i], H_ROW, i, num, x0, y, pw);
                }
                num++;
                y += 50;
            }
            if (l->n == 0) {
                text_draw(&mc, face_regular, 13, x0, y + 10, GFX_RGB(UI_TEXT3),
                          s->view == V_QUEUE ? "Nothing is queued: right-click a song to add it." : "No songs here.");
            }
        }
    }
    s->content_h = y + s->scroll + 40 - LIB_TOP;
    /* What is under the chips is not the list's. */
    for (int i = 0; i < s->nhits; i++) {
        if (s->hits[i].r.x >= lx && s->hits[i].r.y < LIB_TOP && s->hits[i].kind != H_NAV) {
            s->hits[i].r = rect_intersect(s->hits[i].r, rect_make(lx, LIB_TOP, cw - lx, ch - LIB_TOP));
        }
    }
    ui_scrollbar(c, rect_make(cw - 8, LIB_TOP + 4, 4, ch - LIB_TOP - 8), s->content_h, ch - LIB_TOP, s->scroll);
}

/* The device picker: a sheet over the library, from the right. */
static void draw_devices(window_t *w, canvas_t *c, sw_t *s)
{
    const int cw = w->content->w, ch = w->content->h, lx = deck_w(w);
    const int sw = cw - lx - 24 < SHEET_W ? cw - lx - 24 : SHEET_W, sx = cw - sw;
    gfx_fill(c, 0, 0, cw, ch, gfx_rgba(UI_GLASS, 150));
    hit_add(s, rect_make(0, 0, cw, ch), H_SCRIM, 0);
    gfx_chamfer(c, sx, -1, sw + 2, ch + 2, FACET_WINDOW, CORNER_TL | CORNER_BL, GFX_RGB(UI_WINDOW));
    gfx_chamfer_stroke(c, sx, -1, sw + 2, ch + 2, FACET_WINDOW, CORNER_TL | CORNER_BL, GFX_RGB(UI_LINE));
    gfx_fill(c, sx, 40, 2, 40, GFX_RGB(ui_accent));
    hit_add(s, rect_make(sx, 0, sw, ch), H_SHEET, 0);
    const int x = sx + 28, iw = sw - 56;
    text_draw(c, face_bold, 17, x, 46, GFX_RGB(UI_TEXT), "Play on");
    text_draw_ex(c, face_regular, 12, x, 68, GFX_RGB(UI_TEXT3), "Spotify Connect devices signed in to your account", 0, iw);
    /* Close: an outlined diamond with a cross. */
    const int ccx = sx + sw - 30, ccy = 40;
    if (is_hover(s, H_SHEET_X, 0)) {
        gfx_diamond(c, ccx, ccy, 11, GFX_RGB(UI_CARD));
    }
    gfx_diamond_stroke(c, ccx, ccy, 11, GFX_RGB(UI_TEXT3));
    {
        path_t p;
        path_init(&p, segs, 512);
        path_stroke(&p, FX(ccx - 3), FX(ccy - 3), FX(ccx + 3), FX(ccy + 3), 300);
        path_stroke(&p, FX(ccx + 3), FX(ccy - 3), FX(ccx - 3), FX(ccy + 3), 300);
        path_fill(c, &p, GFX_RGB(UI_TEXT2));
    }
    hit_add(s, rect_make(ccx - 14, ccy - 14, 28, 28), H_SHEET_X, 0);
    int y = 96;
    for (int i = 0; i < s->k->ndevices && i < DEVICES_MAX; i++) {
        const device_t *d   = &s->k->devices[i];
        const rect_t    r   = rect_make(x - 10, y, iw + 20, 52);
        const int       hov = is_hover(s, H_DEVROW, i);
        gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(d->active ? UI_HOVER : hov ? UI_CARD : UI_BAR));
        if (d->active) {
            gfx_fill(c, r.x, r.y + FACET_BUTTON, 3, r.h - 2 * FACET_BUTTON, GFX_RGB(ui_accent));
            gfx_diamond(c, x + 8, y + 26, 5, GFX_RGB(ui_accent));
        } else {
            gfx_diamond_stroke(c, x + 8, y + 26, 5, GFX_RGB(hov ? UI_TEXT2 : UI_TEXT3));
        }
        text_draw_ex(c, d->active ? face_bold : face_regular, 14, x + 26, y + 24, GFX_RGB(UI_TEXT), d->name, 0, iw - 40);
        char line[64];
        ksnprintf(line, sizeof(line), "%s%s", d->type, d->active ? "  \xC2\xB7  playing here" : "");
        text_draw_ex(c, face_regular, 12, x + 26, y + 41, GFX_RGB(d->active ? ui_accent : UI_TEXT3), line, 0, iw - 40);
        hit_add(s, r, H_DEVROW, i);
        y += 58;
    }
    if (s->k->ndevices == 0) {
        gfx_diamond_stroke(c, x + 8, y + 18, 4, GFX_RGB(UI_TEXT3));
        text_draw_ex(c, face_regular, 13, x + 22, y + 23, GFX_RGB(UI_TEXT2), "No devices yet: open Spotify on one.", 0,
                     iw - 22);
        y += 44;
    }
    text_draw_ex(c, face_regular, 12, x, ch - 28, GFX_RGB(UI_TEXT3),
                 "The music plays on the device, not here.", 0, iw);
}

/* -- signing in ------------------------------------------------------------------------------------------ */

static rect_t si_card(const window_t *w)
{
    const int cw = w->content->w, ch = w->content->h;
    const int ww = cw - 80 < 620 ? cw - 80 : 620;
    return rect_make((cw - ww) / 2, ch / 2 - 290 > 16 ? ch / 2 - 290 : 16, ww, 580);
}

static void para(canvas_t *c, int x, int y, int w, int size, uint32_t color, const char *text)
{
    /* Wrapped at word ends, a line at a time. */
    const char *p = text;
    char        line[200];
    while (*p != '\0') {
        int n = text_fit(face_regular, size, p, w);
        if (p[n] != '\0') {
            int k = n;
            while (k > 0 && p[k] != ' ') {
                k--;
            }
            n = k > 0 ? k : n;
        }
        ksnprintf(line, sizeof(line), "%.*s", n, p);
        text_draw(c, face_regular, size, x, y, GFX_RGB(color), line);
        y += size + 7;
        p += n;
        while (*p == ' ') {
            p++;
        }
    }
}

static void draw_signin(window_t *w, canvas_t *c, sw_t *s)
{
    const rect_t r = si_card(w);
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_BAR));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
    gfx_fill(c, r.x + 1, r.y + 36, 2, 48, GFX_RGB(ui_accent));
    icon_draw(c, ICON_SPOTIFY, r.x + 30, r.y + 28, 48);
    text_draw(c, face_bold, 22, r.x + 92, r.y + 54, GFX_RGB(UI_TEXT), "Spotify Remote");
    text_draw(c, face_regular, 13, r.x + 92, r.y + 74, GFX_RGB(UI_TEXT3), "Connect it to your Spotify account, once");
    para(c, r.x + 30, r.y + 110, r.w - 60, 13, UI_TEXT2,
         "nyrf is a remote for Spotify Connect: it shows what plays on your phone, computer or speaker, and "
         "controls it - play, skip, seek, volume, your playlists and Liked Songs. Spotify's music is protected, "
         "so nyrf cannot play it itself. Controlling playback needs Spotify Premium.");
    ui_section(c, r.x + 30, r.y + 192, "SIGNING IN, ONCE");
    para(c, r.x + 30, r.y + 214, r.w - 60, 13, UI_TEXT,
         "1. Make a free app at developer.spotify.com (Dashboard, Web API) with the redirect URI "
         "http://127.0.0.1:8888/callback.");
    para(c, r.x + 30, r.y + 256, r.w - 60, 13, UI_TEXT,
         "2. On any computer, run python tools/spotify-login.py and sign in in its browser.");
    para(c, r.x + 30, r.y + 278, r.w - 60, 13, UI_TEXT,
         "3. It writes ~/.config/spotify onto nyrf's home (the NYRFHOME volume) - or paste its two values here:");
    ui_section(c, r.x + 30, r.y + 336, "CLIENT ID");
    const rect_t f1 = rect_make(r.x + 30, r.y + 344, r.w - 60, 36);
    ui_section(c, r.x + 30, r.y + 398, "REFRESH TOKEN");
    const rect_t f2 = rect_make(r.x + 30, r.y + 406, r.w - 60, 36);
    for (int i = 0; i < 2; i++) {
        const rect_t f  = i ? f2 : f1;
        const int    on = s->focus == 2 + i;
        gfx_chamfer(c, f.x, f.y, f.w, f.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_FIELD));
        gfx_chamfer_stroke(c, f.x, f.y, f.w, f.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(on ? ui_accent : UI_LINE));
        if (on) {
            gfx_fill(c, f.x + 1, f.y + FACET_BUTTON, 2, f.h - 2 * FACET_BUTTON, GFX_RGB(ui_accent));
        }
        tf_draw(c, i ? &s->f_refresh : &s->f_client, rect_make(f.x + 12, f.y, f.w - 24, f.h),
                i ? "AQD... (Ctrl+V pastes)" : "32 letters and numbers", on && gui_focused(w));
        hit_add(s, f, H_FIELD, i);
    }
    const rect_t save = rect_make(r.x + 30, r.y + 466, 170, 36);
    ui_button(c, save, "Save and connect", 1, is_hover(s, H_SAVE, 0));
    hit_add(s, save, H_SAVE, 0);
    const rect_t dev = rect_make(r.x + 212, r.y + 466, 230, 36);
    ui_button(c, dev, "Open developer.spotify.com", 0, is_hover(s, H_SAVE, 1));
    hit_add(s, dev, H_SAVE, 1);
    if (s->status[0] != '\0') {
        text_draw_ex(c, face_regular, 12, r.x + 30, r.y + 532, GFX_RGB(s->error != E_NONE ? UI_EMBER : UI_TEXT2), s->status,
                     0, r.w - 60);
    }
}

/* -- the window --------------------------------------------------------------------------------------------- */

static void x_draw(window_t *w, canvas_t *c)
{
    sw_t *s = W(w);
    if (s == NULL) {
        return;
    }
    s->nhits = 0;
    gfx_fill(c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
    if (!s->signed_in) {
        draw_signin(w, c, s);
        return;
    }
    draw_library(w, c, s);
    draw_chips(w, c, s);
    draw_deck(w, c, s);
    if (s->sheet) {
        draw_devices(w, c, s);
    }
    /* What was just done, at the library's foot. */
    if (s->status[0] != '\0' && now_ms() - s->status_ms < 2500) {
        const int tw = text_width(face_regular, 13, s->status) + 52, bx = deck_w(w) + 28, by = w->content->h - 60;
        gfx_chamfer(c, bx, by, tw, 40, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
        gfx_chamfer_stroke(c, bx, by, tw, 40, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_LINE));
        gfx_diamond(c, bx + 20, by + 20, 4, GFX_RGB(UI_LEAF));
        text_draw(c, face_regular, 13, bx + 34, by + 25, GFX_RGB(UI_TEXT), s->status);
    }
}

static void start_worker(window_t *w)
{
    sw_t *s = W(w);
    sp_t *k = kzalloc(sizeof(sp_t));
    if (k == NULL) {
        return;
    }
    s->signed_in = cfg_load(k);
    if (!s->signed_in) {
        kfree(k);
        return;
    }
    if (sched_create("spotify", worker_main, k, SCHED_PRIO_SHELL) < 0) {
        kfree(k);
        return;
    }
    s->k = k;
    want_view(w, V_HOME, NULL, NULL, NULL);
}

static void stop_worker(sw_t *s)
{
    sp_t *k = s->k;
    if (k == NULL) {
        return;
    }
    /* It may be in the middle of a request: let go, not waited for -
     * the desktop must not stop while Spotify takes its time. */
    k->quit = 1;
    sched_preempt_disable();
    if (k->done) {
        sched_preempt_enable();
        sp_free(k);
    } else {
        k->orphan = 1;
        sched_preempt_enable();
    }
    s->k = NULL;
}

static void save_signin(window_t *w)
{
    sw_t       *s  = W(w);
    const char *id = tf_text(&s->f_client), *rt = tf_text(&s->f_refresh);
    if (id[0] == '\0' || rt[0] == '\0') {
        s->error = E_SIGNIN;
        ksnprintf(s->status, sizeof(s->status), "Both are needed: the Client ID and the refresh token.");
        return;
    }
    sp_t *tmp = kzalloc(sizeof(sp_t)); /* too big for the desktop's stack */
    if (tmp == NULL) {
        return;
    }
    cfg_load(tmp); /* the addresses a test set, kept */
    ksnprintf(tmp->client_id, sizeof(tmp->client_id), "%s", id);
    ksnprintf(tmp->refresh, sizeof(tmp->refresh), "%s", rt);
    cfg_save(tmp);
    kfree(tmp);
    s->error = E_NONE;
    ksnprintf(s->status, sizeof(s->status), "Saved. Connecting\xE2\x80\xA6");
    start_worker(w);
}

/* Play the song at index i of the view: in its context if it has one. */
static void play_row(window_t *w, int i)
{
    sw_t         *s = W(w);
    const list_t *l = s->list;
    if (l == NULL || i < 0 || i >= l->n) {
        return;
    }
    const item_t *it = &l->items[i];
    if (it->kind != I_TRACK) {
        return;
    }
    if ((s->view == V_PLAYLIST || s->view == V_ALBUM) && s->view_uri[0] != '\0') {
        push(s, C_PLAY_CONTEXT, 0, s->view_uri, it->uri, NULL);
        return;
    }
    /* No context of its own: the songs of the list, from this one. */
    size_t cap = 64 + (size_t)l->n * 90;
    char  *json = kmalloc(cap);
    if (json == NULL) {
        return;
    }
    size_t o   = (size_t)ksnprintf(json, cap, "{\"uris\":[");
    int    first = 1, at = 0, pos = 0;
    for (int k = 0; k < l->n; k++) {
        if (l->items[k].kind != I_TRACK || (s->view == V_SEARCH && l->items[k].section != 0)) {
            continue;
        }
        if (k == i) {
            pos = at;
        }
        o += (size_t)ksnprintf(json + o, cap - o, "%s\"%s\"", first ? "" : ",", l->items[k].uri);
        first = 0;
        at++;
    }
    ksnprintf(json + o, cap - o, "],\"offset\":{\"position\":%d}}", pos);
    push(s, C_PLAY_URIS, 0, NULL, NULL, json);
}

static void open_item(window_t *w, const item_t *it)
{
    sw_t *s = W(w);
    if (it->kind == I_PLAYLIST) {
        want_view(w, V_PLAYLIST, it->id, it->uri, NULL);
    } else if (it->kind == I_ALBUM) {
        want_view(w, V_ALBUM, it->id, it->uri, NULL);
    } else if (it->kind == I_ARTIST) {
        push(s, C_PLAY_CONTEXT, 0, it->uri, NULL, NULL);
    } else {
        char *json = kmalloc(160);
        if (json != NULL) {
            ksnprintf(json, 160, "{\"uris\":[\"%s\"]}", it->uri);
            push(s, C_PLAY_URIS, 0, NULL, NULL, json);
        }
    }
}

static window_t *menu_win;
static char      menu_uri[80];

static void pick(void *ctx, int id)
{
    window_t *w = ctx;
    sw_t     *s = w == menu_win && w != NULL ? W(w) : NULL;
    if (s == NULL) {
        return;
    }
    if (id >= 100 && id < 100 + DEVICES_MAX) {
        push(s, C_TRANSFER, 0, s->k->devices[id - 100].id, NULL, NULL);
    } else if (id == 1) {
        push(s, C_QUEUE, 0, menu_uri, NULL, NULL);
        ksnprintf(s->status, sizeof(s->status), "Added to the queue");
        s->status_ms = now_ms();
    }
    gui_redraw(w);
}

static int hit_at(const sw_t *s, int x, int y, int *index)
{
    for (int i = s->nhits - 1; i >= 0; i--) {
        if (rect_contains(s->hits[i].r, x, y)) {
            *index = s->hits[i].index;
            return s->hits[i].kind;
        }
    }
    *index = -1;
    return H_NONE;
}

static int along(const sw_t *s, int kind, int x)
{
    for (int i = 0; i < s->nhits; i++) {
        if (s->hits[i].kind == kind) {
            const rect_t r = s->hits[i].r;
            const int    v = (x - r.x) * 1000 / (r.w > 0 ? r.w : 1);
            return v < 0 ? 0 : v > 1000 ? 1000 : v;
        }
    }
    return 0;
}

static void x_event(window_t *w, const gui_event_t *e)
{
    sw_t *s = W(w);
    if (s == NULL) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        int       i;
        const int k = hit_at(s, e->x, e->y, &i);
        s->focus    = k == H_FIELD ? 2 + i : k == H_SEARCH ? 1 : 0;
        const list_t *l = s->list;
        switch (k) {
        case H_NAV:
            if (nav_view[i] == V_SEARCH) {
                s->view  = V_SEARCH;
                s->focus = 1;
                s->scroll = 0;
            } else {
                want_view(w, nav_view[i], NULL, nav_view[i] == V_LIKED ? "" : NULL, NULL);
            }
            break;
        case H_PLAYLIST:
            if (s->home != NULL && i < s->home->nextra) {
                want_view(w, V_PLAYLIST, s->home->extra[i].id, s->home->extra[i].uri, NULL);
            }
            break;
        case H_PLAY:
            s->st.playing = !s->st.playing; /* at once; the next poll says if it was so */
            s->st.at_ms   = now_ms();
            push(s, s->st.playing ? C_PLAY : C_PAUSE, 0, NULL, NULL, NULL);
            break;
        case H_PREV: push(s, C_PREV, 0, NULL, NULL, NULL); break;
        case H_NEXT: push(s, C_NEXT, 0, NULL, NULL, NULL); break;
        case H_SHUFFLE:
            s->st.shuffle = !s->st.shuffle;
            push(s, C_SHUFFLE, s->st.shuffle, NULL, NULL, NULL);
            break;
        case H_REPEAT:
            s->st.repeat = (s->st.repeat + 1) % 3;
            push(s, C_REPEAT, s->st.repeat, NULL, NULL, NULL);
            break;
        case H_LIKE:
            if (s->st.id[0] != '\0') {
                s->st.liked = !s->st.liked;
                push(s, C_LIKE, s->st.liked, s->st.id, NULL, NULL);
            }
            break;
        case H_BAR:
        case H_VOL:
            s->drag     = k == H_BAR ? 1 : 2;
            s->drag_val = along(s, k, e->x);
            break;
        case H_DEVICES:
        case H_BANNER:
            push(s, C_DEVICES, 0, NULL, NULL, NULL);
            s->want_devices_menu = 1;
            s->sheet             = 1;
            break;
        case H_SCRIM:
        case H_SHEET_X: s->sheet = 0; break;
        case H_DEVROW:
            if (i >= 0 && i < s->k->ndevices) {
                push(s, C_TRANSFER, 0, s->k->devices[i].id, NULL, NULL);
                s->sheet = 0;
            }
            break;
        case H_ROW:
            if (e->button & MOUSE_RIGHT) {
                if (l != NULL && i < l->n) {
                    ksnprintf(menu_uri, sizeof(menu_uri), "%s", l->items[i].uri);
                    const menu_item_t items[] = { { "Add to queue", 1, 0 } };
                    int               mx, my;
                    gui_mouse_pos(&mx, &my);
                    menu_win = w;
                    menu_open(mx, my, items, 1, pick, w);
                }
            } else {
                play_row(w, i);
            }
            break;
        case H_CARD: {
            const item_t *it = NULL;
            if (l != NULL && i >= 1000 && i - 1000 < l->nextra) {
                it = &l->extra[i - 1000];
            } else if (l != NULL && i >= 0 && i < l->n) {
                it = &l->items[i];
            }
            if (it != NULL && it->kind == I_TRACK && s->view == V_HOME) {
                play_row(w, i);
            } else if (it != NULL) {
                open_item(w, it);
            }
            break;
        }
        case H_BIGPLAY:
            if (s->view == V_LIKED || s->view == V_QUEUE) {
                play_row(w, 0);
            } else if (s->view_uri[0] != '\0') {
                push(s, C_PLAY_CONTEXT, 0, s->view_uri, NULL, NULL);
            }
            break;
        case H_FIELD:
            for (int h = 0; h < s->nhits; h++) {
                if (s->hits[h].kind == H_FIELD && s->hits[h].index == i) {
                    const rect_t r = s->hits[h].r;
                    tf_mouse(i ? &s->f_refresh : &s->f_client, rect_make(r.x + 12, r.y, r.w - 24, r.h), e);
                }
            }
            break;
        case H_SAVE:
            if (i == 0) {
                save_signin(w);
            } else {
                web_open_url("https://developer.spotify.com/dashboard");
            }
            break;
        default: break;
        }
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_MOVE: {
        if (s->drag != 0) {
            s->drag_val = along(s, s->drag == 1 ? H_BAR : H_VOL, e->x);
            gui_redraw(w);
            break;
        }
        int       i;
        const int k = hit_at(s, e->x, e->y, &i);
        if (k != s->hover || i != s->hover_i) {
            s->hover   = k;
            s->hover_i = i;
            gui_redraw(w);
        }
        gui_set_cursor(k == H_FIELD || k == H_SEARCH ? CURSOR_TEXT : CURSOR_ARROW);
        break;
    }
    case GUI_MOUSE_UP:
        if (s->drag == 1) {
            const uint32_t to = (uint32_t)((uint64_t)s->drag_val * s->st.duration / 1000);
            s->st.progress    = to;
            s->st.at_ms       = now_ms();
            push(s, C_SEEK, (int)to, NULL, NULL, NULL);
        } else if (s->drag == 2) {
            s->st.volume = s->drag_val / 10;
            push(s, C_VOLUME, s->drag_val / 10, NULL, NULL, NULL);
        }
        s->drag = 0;
        gui_redraw(w);
        break;
    case GUI_LEAVE:
        s->hover = H_NONE;
        gui_redraw(w);
        break;
    case GUI_WHEEL: {
        const int max = s->content_h - (w->content->h - LIB_TOP);
        s->scroll += e->wheel * 60;
        s->scroll = s->scroll > max ? max : s->scroll;
        s->scroll = s->scroll < 0 ? 0 : s->scroll;
        gui_redraw(w);
        break;
    }
    case GUI_KEY: {
        textfield_t *f = s->focus == 1 ? &s->query : s->focus == 2 ? &s->f_client : s->focus == 3 ? &s->f_refresh : NULL;
        if (e->key == 0x1B && s->sheet) {
            s->sheet = 0;
        } else if (e->key == 0x06 || e->key == 0x0B) { /* Ctrl+F, Ctrl+K */
            s->view  = V_SEARCH;
            s->focus = 1;
        } else if (f != NULL) {
            const int r = tf_key(f, e);
            if (r == TF_ENTER && s->focus == 1 && tf_text(&s->query)[0] != '\0') {
                want_view(w, V_SEARCH, NULL, NULL, tf_text(&s->query));
            } else if (r == TF_ENTER && s->focus >= 2) {
                if (s->focus == 2) {
                    s->focus = 3;
                } else {
                    save_signin(w);
                }
            } else if (r == TF_ESCAPE) {
                s->focus = 0;
            }
        } else if (e->key == ' ' && s->signed_in) {
            s->st.playing = !s->st.playing;
            s->st.at_ms   = now_ms();
            push(s, s->st.playing ? C_PLAY : C_PAUSE, 0, NULL, NULL, NULL);
        } else if ((e->key == KEY_LEFT || e->key == KEY_RIGHT) && s->signed_in && s->st.duration > 0) {
            int64_t to = (int64_t)position(s) + (e->key == KEY_LEFT ? -10000 : 10000);
            to         = to < 0 ? 0 : to > (int64_t)s->st.duration ? (int64_t)s->st.duration : to;
            s->st.progress = (uint32_t)to;
            s->st.at_ms    = now_ms();
            push(s, C_SEEK, (int)to, NULL, NULL, NULL);
        }
        gui_redraw(w);
        break;
    }
    default: break;
    }
}

static void x_tick(window_t *w)
{
    sw_t *s = W(w);
    if (s == NULL) {
        return;
    }
    sp_t *k = s->k;
    if (k == NULL) {
        return;
    }
    int changed = 0;
    sched_preempt_disable();
    if (k->state_gen != s->st_gen && k->state_seq >= s->pushed) {
        /* A state read before the last click was carried out is not let undo it. */
        s->st     = k->state;
        s->st_gen = k->state_gen;
        changed   = 1;
    }
    if (k->error == E_NODEVICE && k->state.active) {
        k->error = E_NONE; /* something plays now: on another device, perhaps */
        k->error_gen++;
    }
    if (k->error_gen != s->err_gen) {
        s->err_gen = k->error_gen;
        s->error   = k->error;
        ksnprintf(s->error_text, sizeof(s->error_text), "%s", k->error_text);
        changed = 1;
        if (s->error == E_SIGNIN) {
            s->signed_in = 0;
            ksnprintf(s->status, sizeof(s->status), "%s", k->error_text);
        }
    }
    list_t *l   = k->list_out;
    k->list_out = NULL;
    const int devices = k->devices_gen != s->dev_gen;
    s->dev_gen        = k->devices_gen;
    const int arts    = k->art_gen != 0;
    k->art_gen        = 0;
    sched_preempt_enable();
    if (l != NULL) {
        if (l->view == V_HOME) {
            kfree(s->home);
            s->home = l;
            if (s->list != NULL && s->list->view != V_HOME) {
                kfree(s->list);
            }
            s->list = l;
        } else {
            if (s->list != s->home) {
                kfree(s->list);
            }
            s->list = l;
        }
        changed = 1;
    }
    if (devices && s->want_devices_menu) {
        s->want_devices_menu = 0;
        changed              = 1; /* the sheet lists them */
    }
    if (s->signed_in && !s->k->error && s->st.active) {
        changed |= s->st.playing; /* the bar runs on */
    }
    if (changed || arts || s->drag) {
        gui_redraw(w);
    }
}

static void x_open(window_t *w)
{
    sw_t *s = kzalloc(sizeof(sw_t));
    w->priv = s;
    if (s == NULL) {
        return;
    }
    tf_init(&s->query, 0, 90);
    tf_init(&s->f_client, 0, 90);
    tf_init(&s->f_refresh, 0, 250);
    s->hover = H_NONE;
    spotify_win = w;
    start_worker(w);
}

static void x_close(window_t *w)
{
    sw_t *s = W(w);
    if (s == NULL) {
        return;
    }
    stop_worker(s);
    if (s->list != s->home) {
        kfree(s->list);
    }
    kfree(s->home);
    tf_free(&s->query);
    tf_free(&s->f_client);
    tf_free(&s->f_refresh);
    kfree(s);
    w->priv     = NULL;
    spotify_win = spotify_win == w ? NULL : spotify_win;
    menu_win    = menu_win == w ? NULL : menu_win;
}

/* For the top bar: what Spotify plays, while the window is open. */
int spotify_status(char *title, size_t tcap, char *artist, size_t acap, int *playing, uint32_t *color)
{
    const sw_t *s = spotify_win != NULL ? W(spotify_win) : NULL;
    if (s == NULL || !s->signed_in || !s->st.active || s->st.title[0] == '\0') {
        return 0;
    }
    if (title != NULL) {
        ksnprintf(title, tcap, "%s", s->st.title);
    }
    if (artist != NULL) {
        ksnprintf(artist, acap, "%s", s->st.artists);
    }
    if (playing != NULL) {
        *playing = s->st.playing;
    }
    if (color != NULL) {
        *color = ui_accent;
    }
    return 1;
}

void spotify_command(int what)
{
    sw_t *s = spotify_win != NULL ? W(spotify_win) : NULL;
    if (s == NULL || s->k == NULL) {
        return;
    }
    if (what == 0) {
        s->st.playing = !s->st.playing;
        s->st.at_ms   = now_ms();
        push(s, s->st.playing ? C_PLAY : C_PAUSE, 0, NULL, NULL, NULL);
    } else {
        push(s, what > 0 ? C_NEXT : C_PREV, 0, NULL, NULL, NULL);
    }
    gui_redraw(spotify_win);
}

const app_t app_spotify = {
    .name = "Spotify Remote", .icon = ICON_SPOTIFY, .w = 1100, .h = 700, .min_w = 820, .min_h = 560, .flags = APP_SEAMLESS,
    .open = x_open, .draw = x_draw, .event = x_event, .tick = x_tick, .tick_ms = 100, .close = x_close,
};
