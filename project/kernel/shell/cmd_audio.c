/* play: sound files from the shell - WAV and FLAC, through the sound card.
 *
 *   play file...        each in turn, a line that shows where it is; Ctrl+C stops
 *   play -t file...     decoded as fast as it goes, not heard: for FLAC, the
 *                       audio's MD5 checked against the one the file carries
 *
 * On kernel/lib/audio.c, as Music is; the stream is the sound card's one
 * (sound.h), so while Music plays, play waits its turn - it says so. */

#include <kernel/audio.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

static void clock_of(char *out, size_t cap, uint64_t secs)
{
    ksnprintf(out, cap, "%lu:%02lu", (unsigned long)(secs / 60), (unsigned long)(secs % 60));
}

static void nap(int ms)
{
    nysh_unlock();
    const uint64_t t = timer_ms_to_ticks((uint64_t)ms);
    sched_sleep(t > 0 ? t : 1);
    nysh_lock();
}

static int test_one(const char *path)
{
    char     err[96];
    audio_t *a = audio_open(path, err, sizeof(err));
    if (a == NULL) {
        term_printf(C_RED "play: %s: %s" C_RESET "\n", path, err);
        return 1;
    }
    const audio_info_t *in = audio_info(a);
    const uint64_t      t0 = timer_now_ns();
    uint64_t            frames;
    const int           r  = audio_verify(a, &frames);
    const uint64_t      ms = (timer_now_ns() - t0) / 1000000;
    const uint64_t      secs = in->rate > 0 ? frames / in->rate : 0;
    term_printf("%s%s" C_RESET "  %s, %u Hz, %d ch, %d bits: %lu frames (%lu.%01lu s) in %lu ms",
                r == 0 ? C_RED : C_GREEN, path, in->kind, in->rate, in->channels, in->bits, (unsigned long)frames,
                (unsigned long)secs, (unsigned long)(in->rate > 0 ? frames % in->rate * 10 / in->rate : 0), (unsigned long)ms);
    if (r == 1) {
        term_puts(C_GREEN ", MD5 matches" C_RESET "\n");
    } else if (r == 0) {
        term_puts(C_RED ", MD5 DOES NOT MATCH" C_RESET "\n");
    } else {
        term_puts(C_GREY ", nothing to check against" C_RESET "\n");
    }
    if (in->frames != 0 && frames != in->frames) {
        term_printf(C_YELLOW "  the file says %lu frames" C_RESET "\n", (unsigned long)in->frames);
    }
    audio_close(a);
    return r == 0 || (in->frames != 0 && frames != in->frames);
}

/* One file through the stream: 0, 1 on an error, 130 when Ctrl+C stopped it. */
static int play_one(const char *path)
{
    char     err[96];
    audio_t *a = audio_open(path, err, sizeof(err));
    if (a == NULL) {
        term_printf(C_RED "play: %s: %s" C_RESET "\n", path, err);
        return 1;
    }
    const audio_info_t *in  = audio_info(a);
    int16_t            *out = kmalloc(sizeof(int16_t) * 2 * 4800);
    audio_feed_t        feed;
    if (out == NULL || !audio_feed_init(&feed, a, SOUND_RATE)) {
        kfree(out);
        audio_close(a);
        term_puts(C_RED "play: out of memory" C_RESET "\n");
        return 1;
    }
    char total[16];
    clock_of(total, sizeof(total), in->rate > 0 ? in->frames / in->rate : 0);
    term_printf(C_BOLD "%s" C_RESET C_GREY "%s%s  %s, %u Hz" C_RESET "\n", in->title[0] != '\0' ? in->title : path,
                in->artist[0] != '\0' ? " \xC2\xB7 " : "", in->artist, in->kind, in->rate);
    uint64_t written = 0, shown = (uint64_t)-1;
    int      status  = 0;
    for (;;) {
        if (nysh_interrupted()) {
            status = 130;
            break;
        }
        const uint64_t heard = sound_stream_played() * in->rate / SOUND_RATE;
        if (heard / in->rate != shown) {
            shown = heard / in->rate;
            char now[16];
            clock_of(now, sizeof(now), shown);
            term_printf("\r  %s / %s ", now, total);
        }
        const uint32_t space = sound_stream_space();
        if (space < 2400) {
            nap(10);
            continue;
        }
        /* No more than fits: what the stream cannot take would be lost. */
        const uint32_t want = space < 4800 ? space : 4800;
        const uint32_t k    = audio_feed(&feed, out, want);
        written += sound_stream_write(out, k);
        if (k < want) {
            break; /* the end */
        }
    }
    /* What is queued, heard out - unless it was stopped. */
    while (status == 0 && sound_stream_played() < written && !nysh_interrupted()) {
        nap(20);
    }
    if (nysh_interrupted()) {
        status = 130;
    }
    term_puts("\n");
    audio_feed_free(&feed);
    kfree(out);
    audio_close(a);
    return status;
}

static int cmd_play(int argc, char **argv)
{
    int test = 0, first = 1;
    if (argc > 1 && strcmp(argv[1], "-t") == 0) {
        test = 1, first = 2;
    }
    if (first >= argc) {
        term_puts(C_RED "usage: play [-t] file.wav|file.flac..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    if (test) {
        for (int i = first; i < argc; i++) {
            char abs[VFS_PATH_MAX];
            if (vfs_absolute(argv[i], nysh_cwd(), abs, sizeof(abs)) != VFS_OK) {
                continue;
            }
            status |= test_one(abs);
        }
        return status;
    }
    if (!sound_available()) {
        term_puts(C_RED "play: there is no sound card" C_RESET C_GREY " (QEMU: -device ich9-intel-hda -device hda-output)" C_RESET "\n");
        return 1;
    }
    if (!sound_stream_open()) {
        term_puts(C_RED "play: something else is playing (Music?)" C_RESET "\n");
        return 1;
    }
    for (int i = first; i < argc && status != 130; i++) {
        char abs[VFS_PATH_MAX];
        if (vfs_absolute(argv[i], nysh_cwd(), abs, sizeof(abs)) != VFS_OK) {
            continue;
        }
        sound_stream_flush();
        const int s = play_one(abs);
        status      = s != 0 ? s : status;
    }
    sound_stream_close();
    return status;
}

const command_t cmds_audio[] = {
    { "play", "[-t] file...", "play WAV or FLAC files; -t: decode and check them", "desktop", cmd_play, NULL, 0 },
};
const int cmds_audio_count = (int)(sizeof(cmds_audio) / sizeof(cmds_audio[0]));
