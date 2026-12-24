/* The boot log: everything the kernel says on COM1, kept, and written to
 * the home directory - so a machine with no serial port, a laptop, can be
 * debugged from a file brought back to another computer (kernel/dev/bootlog.c).
 *
 * From the kernel's first line, every byte sent to the serial line is also
 * copied here, with the terminal's colours and cursor movements taken out,
 * so the file reads as plain text in any editor. That includes the shell's
 * session, which is mirrored to COM1: a command run before the log is
 * fetched - lspci, hwinfo - is in it too.
 *
 * Once the home directory is mounted, a task writes the log to
 * ~/.log/boot-N.log, N one more than the last, and keeps the five newest.
 * It writes what is new every two seconds at first and every five after
 * that, so a machine that hangs leaves a log up to a few seconds before
 * the hang; and before a reboot or a shutdown. The first 160 KiB are kept
 * whole and the last 96 KiB after them, with a line saying what was left
 * out between. */
#ifndef NYRF_BOOTLOG_H
#define NYRF_BOOTLOG_H

#include <stddef.h>
#include <stdint.h>

void bootlog_init(void);  /* at kernel entry, after serial_init() */
void bootlog_start(void); /* after the home is mounted: the writer task */
void bootlog_flush(void); /* what is new, written now: before a reboot */
const char *bootlog_path(void); /* "" until there is a file */
/* The log as kept, up to cap bytes, for dmesg: its length. */
size_t bootlog_read(char *out, size_t cap);

/* A line for the log with C's formatting (fmt.h), unlike serial_printf's
 * fixed 64-bit arguments: what the drivers use. */
void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* NYRF_BOOTLOG_H */
