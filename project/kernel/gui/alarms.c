/* Alarms and the countdown: kept by the desktop, not by a window, so they
 * go off whether Clock is open or not.
 *
 * An alarm is a time of day where the person is (timer_localtime), on some
 * days of the week or once. Each minute as it starts, the ones for it ring:
 * a notification, and the chime every two seconds for half a minute -
 * until the notification is clicked, or Stop in Clock. One that rings once
 * turns itself off. They are kept in ~/.config/alarms, a line each:
 * "07:30 31 1 Work" - the time, the days (1 Monday ... 64 Sunday, 0 once),
 * on or off, the label. */

#include "priv.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define ALARMS_FILE NYSH_HOME "/.config/alarms"
#define RING_MS     30000

alarm_t alarms[ALARMS_MAX];
int     nalarms;

static int      last_stamp = -1;
static uint64_t ring_until, last_chime;
static char     ring_what[64];

/* The countdown: when it ends while running; what was left when paused. */
static uint64_t cd_end, cd_left, cd_total;
static int      cd_on;

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static int num(const char **s)
{
    int v = 0;
    while (**s >= '0' && **s <= '9') {
        v = v * 10 + (*(*s)++ - '0');
    }
    return v;
}

void alarms_load(void)
{
    char    *data;
    uint64_t len;
    nalarms = 0;
    if (vfs_read_file(ALARMS_FILE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    for (const char *s = data; s < data + len && nalarms < ALARMS_MAX;) {
        alarm_t a;
        memset(&a, 0, sizeof(a));
        a.hour = num(&s);
        if (*s == ':') {
            s++;
        }
        a.minute = num(&s);
        s += *s == ' ';
        a.days = num(&s);
        s += *s == ' ';
        a.on = num(&s);
        s += *s == ' ';
        int k = 0;
        while (s < data + len && *s != '\n') {
            if (k < (int)sizeof(a.label) - 1) {
                a.label[k++] = *s;
            }
            s++;
        }
        s++;
        if (a.hour < 24 && a.minute < 60) {
            alarms[nalarms++] = a;
        }
    }
    kfree(data);
}

void alarms_save(void)
{
    char   buf[ALARMS_MAX * 80];
    size_t n = 0;
    for (int i = 0; i < nalarms; i++) {
        n += (size_t)ksnprintf(buf + n, sizeof(buf) - n, "%02d:%02d %d %d %s\n", alarms[i].hour, alarms[i].minute,
                               alarms[i].days, alarms[i].on, alarms[i].label);
    }
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(ALARMS_FILE, NULL, buf, n, 0);
}

/* 0 Monday ... 6 Sunday. */
static int monday_index(int y, int m, int d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    y -= m < 3;
    const int sunday0 = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    return (sunday0 + 6) % 7;
}

static void ring(const char *title, const char *what)
{
    ksnprintf(ring_what, sizeof(ring_what), "%s", what);
    ring_until = now_ms() + RING_MS;
    last_chime = now_ms();
    gui_notify_held(title, what); /* with the first chime */
}

int alarms_ringing(void)
{
    return ring_until > now_ms();
}

const char *alarms_ringing_what(void)
{
    return ring_what;
}

void alarms_silence(void)
{
    ring_until = 0;
}

void alarms_tick(void)
{
    rtc_time_t t;
    timer_localtime(&t);
    const int stamp = (int)t.day * 1440 + t.hour * 60 + t.minute;
    if (stamp != last_stamp) {
        /* Not at the first look: a boot at 07:30:40 does not ring 07:30's. */
        if (last_stamp >= 0) {
            const int wd    = monday_index(t.year, t.month, t.day);
            int       saved = 0;
            for (int i = 0; i < nalarms; i++) {
                alarm_t *a = &alarms[i];
                if (!a->on || a->hour != t.hour || a->minute != t.minute || (a->days != 0 && !(a->days & (1 << wd)))) {
                    continue;
                }
                char what[64];
                ksnprintf(what, sizeof(what), "%02d:%02d%s%s", a->hour, a->minute, a->label[0] != '\0' ? "  \xC2\xB7  " : "",
                          a->label);
                ring("Alarm", what);
                if (a->days == 0) {
                    a->on = 0;
                    saved = 1;
                }
            }
            if (saved) {
                alarms_save();
            }
        }
        last_stamp = stamp;
    }
    if (cd_on && now_ms() >= cd_end) {
        cd_on    = 0;
        cd_left  = 0;
        cd_total = 0; /* done: ready to be set again */
        ring("Timer", "Time is up.");
    }
    if (alarms_ringing() && now_ms() - last_chime >= 2000) {
        last_chime = now_ms();
        sound_play(SFX_CHIME);
    }
}

void cd_start(uint64_t ms)
{
    cd_total = ms;
    cd_left  = ms;
    cd_end   = now_ms() + ms;
    cd_on    = 1;
}

void cd_pause(void)
{
    if (cd_on) {
        cd_left = cd_end > now_ms() ? cd_end - now_ms() : 0;
        cd_on   = 0;
    }
}

void cd_resume(void)
{
    if (!cd_on && cd_left > 0) {
        cd_end = now_ms() + cd_left;
        cd_on  = 1;
    }
}

void cd_reset(void)
{
    cd_on = 0;
    cd_left = cd_total = 0;
}

int cd_running(void)
{
    return cd_on;
}

uint64_t cd_left_ms(void)
{
    return cd_on ? (cd_end > now_ms() ? cd_end - now_ms() : 0) : cd_left;
}

uint64_t cd_total_ms(void)
{
    return cd_total;
}
