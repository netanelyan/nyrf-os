/* The shell - the task that owns the terminal.
 *
 * It reads keys from the input queue, edits a command line, and runs a small
 * set of built-in commands that expose the clock and the scheduler: the
 * calibration results, the task list, latency histograms, and `bench`, which
 * puts the system under load and measures it - the measurement POC 2 exists
 * to make.
 *
 * It is also the terminal's only writer (see terminal.h), so it refreshes the
 * status bar itself: it waits for input with a timeout that expires on each
 * second boundary, and redraws the bar whenever it wakes past one.
 */
#ifndef NYRF_SHELL_H
#define NYRF_SHELL_H

/* The task entry point; never returns. */
void shell_main(void *arg);

#endif /* NYRF_SHELL_H */
