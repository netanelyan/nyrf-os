# nyrf OS — `project/`: clock, scheduler, terminal

The source tree [nyrf OS](../README.md) grows in, and with it the second proof
of concept. POC 1 ([`poc1/`](../poc1/), kept as the proof snapshot) proved
that our own bootloader can take a bare machine from the firmware and hand it
to our own kernel. POC 2 builds, on top of that, the layer the whole project is
judged on: a calibrated clock, a preemptive scheduler that switches in bounded
time, and a terminal to drive both and watch them work.

Everything in this folder is self-contained: build and run it from here.
[`STRUCTURE.md`](STRUCTURE.md) is a file-by-file guide, starting from the boot
path.

![POC 2 running: the shell after `bench`, with the live status bar at the
bottom](pocproof.png)

## What POC 2 does

The kernel boots exactly as in POC 1, loads its own GDT, TSS and IDT and its
physical memory manager (both written before POC 2; see
[`STRUCTURE.md`](STRUCTURE.md)), and then:

1. **finds the hardware** through ACPI: RSDP → XSDT → the MADT (where the
   local APIC and IO APIC are, and how ISA IRQs are wired to them) and the HPET
2. **replaces the interrupt controller**: the legacy 8259 PIC is remapped and
   masked, the local APIC and IO APIC take over
3. **calibrates the clock**: five 10 ms windows on the HPET, counting how far
   the TSC and the LAPIC timer move in each, median taken
4. **starts a 1 kHz tick** from the LAPIC timer, and timestamps every tick
5. **starts the scheduler**: `kernel_main` becomes the idle task, and the shell
   becomes the first real one
6. **runs a shell**, nysh, in a terminal emulator of its own drawn on the
   framebuffer, fed by the PS/2 keyboard and by COM1, which mirrors the screen

Interrupts are enabled exactly once, as the last step. Everything before it —
calibration above all — is straight-line polled code that nothing can
interrupt.

## Why this part

The research document (section 1.2, question ד) names the project's own
problem: the scheduler itself is a source of inconsistency. A context switch
that takes 2 µs once and 40 µs the next turns into a frame loop that stutters.
POC 1 deliberately measured nothing about time, because there was nothing to
measure it with. POC 2 is the first point at which the project's metric —
timing consistency — exists at all, so every design choice below was made to
keep timing bounded, and every timing-relevant path is measured.

## Flow

```
_start -> kernel_main                                   (interrupts off from here)
  -> gdt_init, idt_init           our tables; 0-31 fatal, 32-255 dispatched
  -> pmm_init                     bitmap over the UEFI memory map
  -> acpi_init, acpi_parse_madt   RSDP -> XSDT -> MADT, HPET
  -> pic_disable                  8259 moved to 0x20-0x2F and masked
  -> lapic_init, ioapic_init      APIC enabled, every IO APIC pin masked
  -> clock_init                   HPET (or PIT) as the ruler; TSC and LAPIC
                                  timer calibrated against it, 5 x 10 ms
  -> term_init                    the framebuffer becomes a 105x31 grid of 12x24 cells
  -> sched_init                   this context becomes the idle task
  -> ps2kbd_init, serial_input_init   IRQ 1 and IRQ 4 routed through the IO APIC
  -> serial_tx_start              serial output through a ring and a writer task
  -> sched_spawn("shell")
  -> clock_start                  LAPIC timer periodic, 1000 Hz, vector 0xE0
  -> sched_start                  sti - the first tick switches to the shell
idle: sti; hlt, forever
```

## The clock

Three hardware clocks, each used for what it is good at
([`kernel/time/clock.c`](kernel/time/clock.c)):

| clock | frequency | cost to read | role |
| --- | --- | --- | --- |
| HPET | published, in femtoseconds | slow (MMIO) | the ruler |
| TSC | unknown, measured | one instruction | every timestamp |
| LAPIC timer | unknown, measured | — | the tick interrupt |

The PIT is the fallback ruler when the firmware publishes no HPET, as the
research document's decision 3 specified; it is tested with
`-machine q35,hpet=off`.

- **Median of five.** A single 10 ms window can land on a moment when
  something else stole time. The spread of the five is logged, so the
  calibration states how far it can be trusted.
- **No division on the hot path.** The TSC-to-nanoseconds ratio becomes a
  32.32 fixed-point multiplier at calibration; measurements stay in raw cycles
  and are converted only when printed.
- **Every tick is measured.** The handler's first instruction reads the TSC;
  the interval since the previous tick, minus the nominal interval, is the
  tick error. A tick more than 10% off is logged with its timestamp, and a
  period with no tick at all is counted as missed (feature 4, step 7).
- **Lost ticks are caught up.** A hypervisor busy elsewhere can merge timer
  interrupts: under WHPX, up to 15% of them in a session, and `sleep 5000` then
  took 6.2 s. After a long interval, the tick count is now set to the number
  of ticks the TSC says are due. It is reset to that number rather than
  increased by an estimate for each gap, so jitter (one late tick, then an
  early one) cannot push it ahead. The task that was running is charged for
  the skipped ticks, so CPU shares still add up. `clock` shows ticks taken and
  ticks caught up. `bench` still counts only delivered interrupts, because
  that is what it measures. On real hardware nothing is caught up.
- **The timer outranks the devices.** It sits at vector 0xE0, above every
  device vector, because the local APIC delivers the highest pending vector
  first: when a keystroke and a tick arrive together, the tick goes first.
- **Wall-clock time** comes from the CMOS RTC, read once at boot; after that it
  is boot time plus TSC uptime.

## The scheduler

Preemptive, priority based, bounded in time
([`kernel/sched/sched.c`](kernel/sched/sched.c)) — the policy section 1.2 and
feature 4 of the research document settled on:

- **32 priority levels.** A ready task always runs before any ready task of
  lower priority, and preempts it immediately, not at the next tick.
- **O(1) selection.** One FIFO per level plus a 32-bit mask of non-empty
  levels; the next task is `bsr` on the mask, then the head of that queue. The
  same few instructions with two tasks or two hundred.
- **Round robin within a level**, 10 ms slices. A task with no one to share
  its level with keeps the CPU without paying for a switch.
- **No allocation anywhere.** Sixteen fixed task slots, sixteen fixed 16 KiB
  stacks, each with a canary checked on every switch and a fill pattern that
  gives `ps` a stack high-water mark.
- **Interrupts-off is the lock.** On one core that is complete, and every
  interrupts-off section is measured (see below).

**The context switch is one `mov`.** Every interrupt from vector 32 up goes
through one assembly path in [`isr.asm`](kernel/arch/x86_64/isr.asm): push the
fifteen registers, call `irq_dispatch`, then load RSP from the value it
returns, pop, and `iretq`. Usually the returned frame is the one just pushed;
when the scheduler switches, it is the frame another task left on its own
stack the last time it was interrupted. So every task that is not running is,
by construction, parked inside an interrupt frame, and resuming any of them is
the same code. A task that gives up the CPU voluntarily — to sleep, block or
yield — does it with `int $0x81`, the same path again. A new task gets a first
frame built by hand in `sched_spawn`, so its first instruction is entered with
an `iretq` too.

Blocking is race-free by contract: `sched_wait()` is called with interrupts
off, after the caller has checked its condition, so an interrupt that makes
the condition true cannot fall between the check and the sleep.

## The terminal

Two layers. [`kernel/term/`](kernel/term/) is a terminal emulator drawn straight
into the framebuffer. [`kernel/shell/`](kernel/shell/) is **nysh**, the shell
that runs in it, with **oh-my-nysh** built in: what oh-my-zsh and its most
popular plugins add to zsh.

![nysh: the powerline prompt, syntax highlighting, an autosuggestion and the
status bar](terminal.png)

### The emulator

- **A VT-style terminal.** It reads UTF-8 and the escape sequences programs
  actually use: cursor movement, erase, insert and delete, scrolling, SGR
  with 16, 256 and 24-bit colour, bold, dim, italic, underline, inverse,
  strikethrough, the alternate screen for full-screen programs, cursor shapes
  (DECSCUSR) and the window title (OSC 0/2).
- **Colours are kept as asked.** A cell stores "palette entry 4" or "the
  default background", not a pixel value, and the theme resolves it when the
  cell is drawn. So `theme` recolours everything on screen, scrollback
  included, without anything being printed again.
- **Three fonts**, Spleen 8x16, 12x24 and 16x32, 1022 glyphs each, switched
  live with `font`. At 1280x800 the default is 12x24: 105x31 cells.
- **Drawn glyphs.** Powerline arrows, rounded corners, block elements, all 256
  Braille patterns and a set of symbols are not taken from the font. They are
  computed at whatever the cell size is, anti-aliased with 4x4 supersampling
  in integer arithmetic, and cached. That is where the prompt's arrows and
  pills come from at every font size, and the graphs in `top` and `life`.
- **2000 lines of scrollback**, on Shift+PgUp/PgDn, with a badge saying how far
  back the view is. Rows are page-sized and scrolling rotates row pointers, so
  a scroll copies nothing.
- **At most 60 frames a second.** Writing only changes cells. Drawing compares
  them with what is on screen and repaints the cells that differ, at most every
  16 ms and whenever the shell is about to wait for a key. A burst of output
  costs one frame, not one per line.
- **The mouse.** The pointer is a sprite drawn over the cells after each
  flush. The pixels it covers are saved and put back before the next one,
  so the renderer underneath never has to know about it.
  - Dragging selects, a double click selects a word and a triple click the
    line. Letting go copies, and the status bar says how much.
  - The middle or right button pastes into the line being edited.
  - The wheel scrolls back. While a full-screen program runs, it sends that
    program arrow keys instead, so `less` and `top` scroll with it.
  - Typing hides the pointer until the mouse moves again.

  Under QEMU or VMware the position is absolute, read through the VMware
  backdoor's pointer protocol, so the host's pointer simply is the guest's,
  with no grab. Elsewhere it is a PS/2 IntelliMouse, wheel included
  ([`kernel/dev/ps2mouse.c`](kernel/dev/ps2mouse.c)). Motion is merged in the
  input queue, so a fast-moving pointer cannot crowd out keystrokes.
- **The status bar** is the live measurement display of feature 7, as
  Powerline segments. It shows uptime, the title, the number of tasks, the CPU
  load with a history whose bars are coloured by their own load, the worst tick
  error of the last second, and the wall clock. The tick error is coloured green
  under 50 µs, yellow under 500 µs and red above that. On a narrow screen the
  bar drops detail rather than parts of itself.

**The serial side.** Everything shown is also sent to COM1, colours included,
so a serial console sees the same session. Three things make that cheap:

- **It is asynchronous.** Under WHPX every byte to the UART is a VM exit,
  about 0.1 ms. Writing synchronously made `help` take 383 ms. Output now goes
  into a 64 KiB ring, which a writer task at priority 15 drains, and `help`
  takes 1.8 ms. Fatal errors bypass the ring, so a crash report is never left
  queued behind it.
- **The line editor redraws locally.** The editor repaints its whole line on
  every key, which is too much for a serial line. The serial side gets a plain
  echo instead.
- **Full-screen programs are not mirrored.** While `top`, `less` or `watch`
  holds the alternate screen, the serial side sees only the switch.

**Semantic marks.** The prompt and every command's output are bracketed with
OSC 133, the shell-integration marks of FinalTerm, iTerm2 and VS Code: prompt
start, input start, output start, and done with an exit status. The emulator
ignores them. `tools/check.py` uses them to find each command's output and
status, rather than guessing from prompt text.

### nysh and oh-my-nysh

- **Prompt themes** (`prompt`): `powerline`, `round`, `lean`, `arrow`,
  `rainbow`, `classic` and `minimal`. `prompt` alone shows a gallery that draws
  each of them. They show who and where, the last exit status, how long a slow
  command took, and the task count and time on the right.
- **Colour themes** (`theme`): `nyrf`, `catppuccin`, `tokyonight`, `gruvbox`,
  `nord`, `dracula`, `rosepine`, `onedark`, `kanagawa`, `everforest`, and
  `latte`, which is light. Prompt segments take their
  text colour from the theme's background, so they read on light and dark
  themes alike.
- **Plugins** (`plugin`), all on by default:
  - syntax highlighting, as in zsh-syntax-highlighting: a command is green if
    it exists and red if not, and options, numbers, strings, variables,
    operators and comments each have their own colour
  - autosuggestions, as in zsh-autosuggestions: the rest of the line, from
    history, greyed out; → accepts it
  - a transient prompt: a finished prompt shrinks to `❯`, so scrollback holds
    commands rather than decorations
  - the right-hand prompt
  - correction: "did you mean `fetch`?"
  - a notification when a command that took over 5 s finishes, as
    oh-my-zsh's bgnotify does: "✔ bench finished in 10.0 s" in the status
    bar, for whoever looked away
- **Editing**: emacs keys (Ctrl+A/E/K/U/W/Y), Ctrl+←/→ by word, ↑/↓ through
  history by prefix, Ctrl+R incremental search, and Tab completion. Completion
  shows a zsh-style menu with each candidate's description and completes
  arguments too, such as task ids for `kill` and theme names for `theme`.
- **The language**: `;`, `&&`, `||`, pipes, quotes, `$VAR` and `$?`, `!!`, `!n`
  and `!prefix`, `#` comments, aliases (`alias ll=ps`) and `export`. There is
  command substitution, as in `echo $(ps | grep -c spin) spinners`, and
  64-bit arithmetic with C's operators plus `**`, as in `$((1 << 40))`. An
  arithmetic expression is expanded first, so `$((N * $(ps | grep -c spin)))` works as
  it does in sh.
- **Pipes without processes.** There are no file descriptors to connect, so a
  pipe is a capture: while a stage runs, the terminal's output goes into a
  64 KiB buffer instead of onto the screen, and the next stage reads that
  buffer. Colours survive the trip. `grep` matches the visible text and shows
  matches in inverse video, so `help | grep sched` looks like `help` with the
  other lines gone. A full-screen command cannot feed a pipe, and an unknown
  command is reported before anything runs, since there is no stderr to
  report it later.
- **Ctrl+C** stops `sleep`, `repeat`, `bench` and `watch`, along with the rest
  of the line. Keys typed in the meantime are kept for the next prompt.
- **Copy and paste** with the mouse (see above). A paste goes into the line
  as text: a newline in it becomes a space, so pasting never runs anything
  by itself.

| group | commands |
| --- | --- |
| shell | `help`, `history`, `alias`, `unalias`, `export`, `env`, `which`, `time`, `repeat`, `echo`, `clear`, `reset`, `true`, `false`, `exit` |
| text | `grep [-vcni]` (smart case), `head`, `tail`, `wc`, `nl`, `sort [-nr]`, `less` (a pager, with `/` to search), `watch [-n ms]` |
| look | `theme`, `font`, `prompt`, `plugin`, `colors`, `glyphs`, `cursor` |
| system | `fetch` (with the logo), `uptime`, `date`, `cal`, `clock`, `cpu`, `mem`, `reboot` |
| scheduler | `ps`, `top` (a live monitor), `spin`, `rt`, `kill`, `stats`, `bench`, `sleep` |
| fun | `banner` (big text drawn from the font), `life` (Conway's Game of Life in Braille), `bigclock` (the time, a screen tall) |

`help` lists them with a line each, and `help <command>` gives the details.

## What is measured

Each metric is a histogram with a fixed log-linear scale (eight sub-buckets
per power of two, every value within 12.5% of its bucket edge) from which min,
p50, p99 and max are read
([`kernel/time/stats.c`](kernel/time/stats.c)). Recording is one bucket
increment, in raw TSC cycles.

| metric | from | to |
| --- | --- | --- |
| tick error | one tick handler entry | the next, minus the nominal interval |
| timer ISR | timer interrupt entry | its exit, the switch included |
| rt wake latency | the tick that made the periodic task ready | its first instruction after waking |
| rt period error | one periodic wake-up | the next, minus the intended period |
| input latency | the keyboard or serial interrupt | the shell processing the key |

Two maxima bound how late the **kernel itself** can make a tick, whatever runs
underneath it: the longest interrupts-off section in task code (`irq_save` and
`irq_restore` time every outermost section, and the scheduler closes and
reopens one that blocks across a switch), and the longest interrupt handler of
any vector. A tick can be held back by at most one of each; tick error well
beyond their sum came from outside the kernel.

`bench` also checks the calibration end to end over its whole window. It
compares the TSC's elapsed time with the HPET's, and the ticks that happened
(delivered plus missed) with the number of LAPIC periods that fit in the
HPET's time. Ten seconds resolves a calibration error that a 10 ms window
cannot.

## Layout

New in POC 2, on top of the tree as it stood after the descriptor tables and
the physical memory manager:

| Path | Contents |
| --- | --- |
| `kernel/acpi/acpi.c` | RSDP/XSDT walk, checksums, MADT parsing |
| `kernel/arch/x86_64/lapic.c` | local APIC: enable, EOI, timer; xAPIC and x2APIC |
| `kernel/arch/x86_64/ioapic.c` | IO APIC redirection, ISA overrides honoured |
| `kernel/arch/x86_64/pic.c` | the 8259, remapped and masked |
| `kernel/arch/x86_64/isr.asm` | now 256 stubs; `irq_common` is the context switch |
| `kernel/arch/x86_64/idt.c` | `idt_register`, `irq_dispatch` |
| `kernel/dev/hpet.c`, `pit.c`, `rtc.c` | the clock hardware |
| `kernel/dev/ps2kbd.c`, `serial_input.c` | the two keyboards |
| `kernel/dev/ps2mouse.c` | the mouse: PS/2 with a wheel, or the VMware absolute pointer |
| `kernel/time/clock.c` | calibration, the tick, time conversion |
| `kernel/time/stats.c` | histograms, the interrupts-off bound |
| `kernel/sched/sched.c` | the scheduler |
| `kernel/input/input.c` | the input queue |
| `kernel/dev/serial_tx.c` | the serial output ring and its writer task |
| `kernel/term/terminal.c` | the terminal emulator: parser, cells, scrollback, drawing |
| `kernel/term/glyph.c`, `theme.c`, `font.c` | drawn glyphs, colour themes, font data |
| `kernel/shell/shell.c` | nysh: commands, plugins, history, aliases, pipes, the status bar |
| `kernel/shell/editor.c`, `prompt.c` | the line editor; prompt themes |
| `kernel/shell/ui.c` | drawing helpers: bars, sparklines, Braille, boxes, Powerline segments |
| `kernel/shell/cmd_*.c` | the commands, one file per group |
| `kernel/shell/arith.c` | `$(( ))`: a precedence-climbing evaluator for 64-bit integers |
| `kernel/lib/fmt.c` | a freestanding `vsnprintf` with widths, for the shell's tables |
| `include/kernel/*.h` | one header per module, each explaining its part |
| `tools/check.py` | the test harness behind `make check` |
| `tools/bdf2c.py` | generates `font.c` from BDF fonts |

Changed from that tree: `main.c` (the POC 2 boot sequence), `idt.h`
(`exception_frame_t` became `interrupt_frame_t`, since it is now also a task's
saved state), `serial.c` (receive functions), `string.c` (`memmove` and
friends, plus a word-at-a-time `memcpy`/`memset`: copying a 2 KiB histogram
byte by byte with interrupts off was, at 4.8 µs, the longest interrupts-off
section in the kernel; it is now 0.7 µs), `serial.h` (the output sink the
ring plugs into), `pmm.c` (a fatal error first drains the serial ring),
`Makefile` (the new `check`).

## Building and running

The toolchain is the same as POC 1's; see [`poc1/README.md`](../poc1/README.md).
On Windows, an MSYS2 install whose UCRT64 environment is out of date may
refuse to install `clang` and `qemu` without a full system upgrade (new
packages replace `gcc-libs`). The CLANG64 environment installs cleanly next
to it:

```sh
pacman -S --needed mingw-w64-clang-x86_64-clang mingw-w64-clang-x86_64-lld \
                   mingw-w64-clang-x86_64-nasm mingw-w64-clang-x86_64-qemu \
                   mingw-w64-clang-x86_64-ncurses
export PATH="/opt/zig:/clang64/bin:$PATH"
```

`ncurses` is listed because QEMU needs its DLL and the package does not pull
it in. Without it, Windows may load an unrelated `libncursesw6.dll` from
elsewhere on PATH, and QEMU then exits silently with status `0xC0000139`.

```sh
cd project
make TOOLCHAIN=zig run-fat     # boot it; type into the window or the console
make TOOLCHAIN=zig check       # ten scripted runs, every criterion judged
make TOOLCHAIN=zig check-hw    # the same session on the real CPU (whpx / kvm)
```

`run-fat` and `run` connect COM1 to the terminal they are started from, so the
shell can be used from there as well as from the QEMU window. On Windows the
Makefile passes QEMU an explicit `TEMP`: a native program started through the
MSYS2 runtime can receive an empty one, and QEMU's writable virtual FAT then
fails with "Permission denied" on `C:\`.

## How it is tested

`make check` runs ten complete sessions with
[`tools/check.py`](tools/check.py), using nothing but the Python standard
library. Each one boots the kernel headless, with COM1 on one TCP socket and
the QEMU monitor on another, and uses the shell the way a person would:

1. waits for the prompt, which boot, calibration and the scheduler all had to
   reach, and reads the kernel's TSC timestamps for kernel entry and prompt.
   Prompts and command output are found by their OSC 133 marks (see
   [the terminal](#the-terminal)), never by matching prompt text, so changing
   the prompt theme cannot break the harness
2. starts three spinners, then **types a command on the emulated PS/2
   keyboard** through the monitor's `sendkey`, and waits for the answer on
   COM1. With the CPU saturated, the shell gets to answer only if preemption
   works.
3. runs `bench 10` and parses its `bench-result` line
4. checks the serial log for exceptions, fatal errors and stray interrupts

The tenth run also saves `build/screen.png`.

**Why under `-icount`.** Without it, the guest's clocks are the host's
clocks, and a desktop OS delivers timer events to an emulator late whenever it
likes. A tick-jitter test would then measure the host. With
`-icount shift=0,sleep=off`, virtual time advances exactly one nanosecond per
guest instruction and idle time is skipped. The TSC, the HPET and the LAPIC
timer all run on that one timebase, so any jitter or lost tick left in the
numbers was put there by the kernel — the thing under test. The cost is that
the absolute times are those of a 1 GHz machine that runs one instruction per
nanosecond, not of real silicon. That is what `make check-hw` is for.

## Success criteria

Defined for this POC in the spirit of POC 1's table: each with a measurement
that leaves no room for interpretation. 1–4 are functional and judged in every
mode. 5–8 are timing, judged under `-icount`, and reported (not judged) on
hardware, for the reason above. 9 and 10 are POC 1's stability and consistency
criteria, kept.

Criterion 1 is timed by the kernel's own clock, not the host's. The first
version of the harness timed boot in host wall-clock seconds, with a 15 s
limit. One run out of ten failed it at 15.8 s, because under `-icount` wall
time measures how fast the host emulates, not anything the kernel does. The
kernel now logs the TSC at entry and at the prompt, and the criterion judges
the difference.

| # | Goal | Criterion |
| - | --- | --- |
| 1 | boots to a shell | kernel entry to shell prompt within 1 s, by the machine's own TSC |
| 2 | input reaches the shell under load | a command typed on PS/2 while 3 never-yielding tasks run is answered |
| 3 | preemption is fair | 3 equal-priority spinners within 2 points of each other |
| 4 | periodic task keeps its period | ≥ 95% of the expected wake-ups in the bench |
| 5 | calibration is right | TSC and tick rate within 0.1% of the HPET over the 10 s bench |
| 6 | no tick is lost | 0 missed ticks under load |
| 7 | real-time task is never late | 0 overruns; wake-up latency max < 100 µs (a tenth of a tick) |
| 8 | the kernel's own delay is bounded | longest interrupts-off section and longest handler each < 50 µs |
| 9 | stable | 5 minutes of `bench` load, no fault, no stray interrupt |
| 10 | consistent | ten runs out of ten |

## Results

`make check` was last run on 2026-12-23, on the build with nysh, pipes, the
mouse and tick catch-up; `make check-hw`, the soak and TCG on 2026-12-21.
QEMU 11.2 and its bundled OVMF,
`-machine q35 -m 512M -cpu qemu64`, on Windows 11 with an Intel Core
i5-1235U.

### `make check`: deterministic time, ten runs, **10/10 passed**

| # | Goal | Measured, over all ten runs | Pass |
| - | --- | --- | --- |
| 1 | boots to a shell | 65–66 ms from kernel entry to prompt (the firmware and bootloader before it: 1.7 s) | yes |
| 2 | input under load | answered in every run | yes |
| 3 | preemption is fair | 33.3% / 33.3% / 33.3% in every run | yes |
| 4 | period kept | 2001 wake-ups in 10 s at 5 ms, every run | yes |
| 5 | calibration | TSC −1 ppm; ticks 0 to +100 ppm, i.e. at most one tick in 10 000 | yes |
| 6 | no tick lost | 10 000 delivered, 0 missed; tick error 14 ns at p99 and at max | yes |
| 7 | real-time task on time | 0 overruns; wake-up latency 0.4 µs at p99 and at max | yes |
| 8 | kernel's own delay | interrupts off at most 0.7 µs; longest handler 0.3 µs | yes |
| 9 | stable | 5 minutes of `bench` on the real CPU, below: no fault, no stray interrupt | yes |
| 10 | consistent | ten out of ten, and the same numbers in all ten | yes |

Under `-icount` one nanosecond is one instruction, so these numbers also
count work. A timer interrupt, its switch included, is about 250
instructions. From the tick to the real-time task's first instruction is
about 400. The longest stretch the kernel ever runs with interrupts off is
about 700: copying a 2 KiB histogram. All of it is identical across runs.

One run's `bench`, as the serial line shows it:

```
❯ bench 10

  bench · 3 spinners at priority 4 · rt every 5 ms at priority 28 · 10 s
  reference  HPET 10.000252 s, TSC 10.000233 s (-1 ppm)
  ticks      10000 delivered, 10000 expected from the HPET (+0 ppm), 0 missed (estimated)
  fairness   █████████▉ 33.3%   █████████▉ 33.3%   █████████▉ 33.3%   spread 0.0 points
  switches   4022 (402 per second)

  metric              samples        min        p50        p99        max   distribution
  tick error            10006      14 ns      14 ns      14 ns      14 ns   █▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁
  timer isr             10006     145 ns     158 ns     286 ns     330 ns   █▁▁▁▁▁▁▁▁▁▁▂▁▁▁▁
  rt wake latency        2001     376 ns     382 ns     382 ns     438 ns   █▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁
  rt period error        2000      12 ns      78 ns      78 ns     136 ns   ▁▁▁▁▁▁▁▁▁▁▁█▁▁▁▁
  input latency             -

  ticks     missed 0 (caught up 0)  ·  anomalies 0 (off by > 99.9 µs)  ·  rt overruns 0
  kernel    switches 4142  ·  dropped input 0  ·  spurious 0  ·  serial dropped 0
  kernel's own bound on tick delay: interrupts off at most 704 ns, longest handler 330 ns
```

The longest interrupts-off section was 0.7 µs before the shell grew, and for
a while after it was 2.0 µs. The new serial ring copied each write into
itself byte by byte with interrupts off, and a screenful of `help` is a few
hundred bytes. It now copies at most 64 bytes per section with `memcpy`, and
the bound is back to 0.7 µs.

### `make check-hw`: the real CPU through WHPX, five runs, **5/5 passed**

Criteria 1–4 judged; the rest are reported, because the host's scheduling is
now part of each measurement.

| Metric | Measured, five runs | Comes from |
| --- | --- | --- |
| timer interrupt, switch included, p99 | 1.2–1.5 µs | the kernel on real silicon |
| real-time wake-up latency, p99 | 1.8–2.5 µs | the kernel on real silicon |
| real-time wake-up latency, max | 12.7–127.7 µs, 0 overruns | mostly the host |
| interrupts off, max | 1.6–18.3 µs | mostly the host |
| longest interrupt handler | 76–440 µs | the host |
| tick error, p99 / max | 105–263 µs / 1.2–11.7 ms | the host |
| ticks delivered vs the HPET | −0.06% to −0.20% (6–20 of 10 000 never arrived) | the host |
| TSC vs the HPET over 10 s | +2 to +10 ppm | the calibration |
| calibration spread, 5 windows | TSC 22–445 ppm, LAPIC 195–833 ppm | the calibration |
| spinner share | 33.3% each | the scheduler |
| kernel entry to prompt | 133–164 ms | the kernel, mostly serial-log VM exits |

How to read it. The p99 values are the kernel's real costs: a tick and its
switch in about a microsecond and a half, a woken real-time task running two
microseconds after its tick. The maxima, and nearly all of the tick error,
belong to the host. The virtual CPU is a Windows thread, and the hypervisor
delivers the virtual timer. When Windows deschedules that thread, the stall
lands inside whatever the guest was doing at that moment — an interrupts-off
section, a handler, the gap between two ticks — and the TSC keeps counting
straight through it. The deterministic run is the control: the same kernel
running the same session, with the host taken out of the timebase, never
keeps interrupts off for more than 0.7 µs.

The TSC calibration, checked over the full 10 s, is right to within 10 ppm on
real hardware. The tick shortfall, up to 0.2%, is too large to be a LAPIC
calibration error: that calibration's own spread was at most 833 ppm. And
every run logged intervals of 1.5 periods or more, which a punctual tick
cannot produce. So it is ticks the host did not deliver.

### Stability: `bench 300` on WHPX, **passed**

Five minutes of three never-yielding tasks and a 200 Hz real-time task. No
exception, no stray interrupt, no stack overflow. 300 000 ticks; 60 001
real-time wake-ups, with p99 latency 4.5 µs, and 2 overruns in the five
minutes (worst wake-up 1.0 ms). Spinner shares stayed between 33.1% and
33.4%. The TSC was +21 ppm
from the HPET over 302 s. The host's worst stall seen in the tick error was
31.5 ms.

### For contrast: plain TCG, three runs

Plain TCG is QEMU's default and what POC 1 was tested on. It passes 3/3 on
the functional criteria. Its timing shows why `make check` does not use it:
with three spinners loading the emulated CPU, only about 56% of the ticks are
delivered, and tick error p99 is 3.15 ms. The emulator cannot keep the virtual
CPU executing and the virtual timer firing on time at once, so the
measurement would be of QEMU.

## Status

**POC 2 passes**: all ten criteria under deterministic time, ten runs out of
ten, and the functional criteria on the real CPU and under plain emulation.
The screenshot at the top is from `make check-hw`: the real CPU, just after a
`bench`.

Still outstanding, as in POC 1: a run on bare metal, outside any hypervisor,
where the tick-jitter numbers would finally be the kernel's alone.

## What POC 2 deliberately is not

- **No paging of our own, no user mode.** Tasks are kernel threads in the
  firmware's identity map, exactly like the kernel before them. A faulting task
  halts the machine rather than being killed, because with no isolation it may
  already have corrupted the scheduler.
- **One core.** "Interrupts off" is only a lock on a single CPU. SMP is open
  question ג of the research document, and would need real spinlocks.
- **No deadline scheduling yet.** Priorities are fixed. The research document
  leaves the exact policy open (section 1.6); this POC shows that the
  mechanism switches in bounded time and loses no ticks, which any later
  policy will rest on.
- **No TSC-deadline timer.** The tick is periodic. TSC-deadline is the
  long-term target in decision 3.
- **No graphics layer.** The terminal draws straight into the framebuffer.
  The double-buffered graphics layer of feature 5 is the next piece of work.
- **No processes or files.** Commands are functions in the shell task. That
  is why a pipe is an output capture and not a channel between programs.

## Third-party data

The terminal fonts are Spleen 8x16, 12x24 and 16x32 by Frederic Cambus, BSD
2-Clause licensed (https://github.com/fcambus/spleen). The 1022 code points
the three sizes share are included, and
[`kernel/term/font.c`](kernel/term/font.c) carries the copyright notice and
licence. Regenerate it with
`python3 tools/bdf2c.py spleen-8x16.bdf spleen-12x24.bdf spleen-16x32.bdf > kernel/term/font.c`.

The colour themes other than `nyrf` follow the published palettes of
Catppuccin (MIT), Tokyo Night (Apache-2.0), Gruvbox (MIT), Nord (MIT),
Dracula (MIT), Rosé Pine (MIT), Atom One Dark (MIT), Kanagawa (MIT) and
Everforest (MIT); each is credited by `theme`.
