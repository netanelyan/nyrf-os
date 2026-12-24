# nyrf OS — `project/`: the kernel

The source tree [nyrf OS](../README.md) grows in. POC 1
([`poc1/`](../poc1/), kept as the proof snapshot) proved that our own
bootloader can take a bare machine from the firmware and hand it to our own
kernel. This tree builds the rest on top of that handoff:

- **The memory and interrupt foundations:** our own descriptor tables, page
  tables and heap.
- **POC 2's layer, the one the whole project is judged on:** a calibrated
  clock, a preemptive scheduler that switches in bounded time, and a terminal
  and shell to drive both and watch them work.
- **A system to use:** files, a desktop with windows and apps of its own, and
  a home directory that is still there after a reboot.

Everything in this folder is self-contained: build and run it from here.
[`STRUCTURE.md`](STRUCTURE.md) is a file-by-file guide, starting from the boot
path. [`../ARCHITECTURE.md`](../ARCHITECTURE.md) has the diagrams.

![nyrf OS: the desktop, with the terminal snapped to the left half running
`fetch` and Monitor on the right](desktop.png)

## What it does

The bootloader is POC 1's. The kernel, in order:

1. **Takes over the CPU.** It loads its own GDT, TSS and IDT, so a fault
   becomes a register dump rather than a reset.
2. **Takes over memory.** A bitmap allocator covers the UEFI memory map. It
   then builds its own four-level page tables:
   - The kernel runs in the higher half, at `0xFFFFFFFF80100000`.
   - All RAM is reached through a direct map at `0xFFFF800000000000`.
   - No page is both writable and executable.
   - No identity map survives, so a null pointer faults.
   - A heap on top of that has size classes and guard pages.
3. **Finds the hardware** through ACPI: RSDP → XSDT → the MADT, which says
   where the local APIC and IO APIC are and how ISA IRQs are wired to them,
   and the HPET.
4. **Replaces the interrupt controller.** The legacy 8259 PIC is masked; the
   local APIC and IO APIC take over.
5. **Calibrates the clock.** It times five 10 ms windows on the HPET, or on
   the PIT if there is none, counting how far the TSC and the LAPIC timer
   move in each, and takes the median.
6. **Starts a 1 kHz tick** from the LAPIC timer, and timestamps every tick.
7. **Starts the scheduler.** `kernel_main` becomes a task named `main`.
8. **Mounts the filesystem:** a ramfs at `/`, filled from the initrd the
   bootloader loaded; then, if a disk keeps one, the home directory as it was
   left.
9. **Brings up the devices a person uses:** the terminal, the PS/2 keyboard
   and mouse, and COM1, which mirrors the screen and is a second keyboard.
10. **Starts the desktop**, which takes the screen and puts the terminal in a
    window on it.
11. **Hands over to the shell**, nysh, and `main` ends.

Every layer from step 1 to the scheduler proves itself with a self-test on
every boot. Together they take about two seconds: a second of ticks, and a
second of tasks.

## Why this part

The research document (section 1.2, question ד) names the project's own
problem: the scheduler itself is a source of inconsistency. A context switch
that takes 2 µs once and 40 µs the next turns into a frame loop that stutters.
POC 1 deliberately measured nothing about time, because there was nothing to
measure it with. This tree is the first point at which the project's metric,
timing consistency, exists at all. So every design choice below was made to
keep timing bounded, and every timing-relevant path is measured.

## Flow

```
_start (low)                      boot page tables, jump to the higher half, own stack
  -> kernel_main                  from its first line, everything on COM1 kept for the boot log
  -> gdt_init, idt_init           our tables; 0-31 fatal, 32-255 dispatched
  -> pmm_init, vmm_init           bitmap over the memory map; our own page tables
  -> heap_self_test               kmalloc/kfree: size classes, guard pages
  -> acpi_init                    RSDP -> XSDT -> MADT, HPET
  -> iommu_init                   VT-d off, if the firmware left it on
  -> pic_disable, lapic_init      8259 masked, local APIC on, IPI self-test
  -> hpet_init                    the ruler (or the PIT, if there is none)
  -> timer_init                   TSC and LAPIC timer calibrated, 5 x 10 ms;
                                  RTC read; 1 kHz tick on vector 0xE0; sti
  -> timer_self_test              a second of ticks against the HPET
  -> sched_init, sched_self_test  this context becomes "main"; fairness,
                                  periods, deadline misses, switch cost
  -> vfs_init                     ramfs at /, the initrd unpacked into it
  -> sysvol_init                  AHCI, NVMe, their partitions; nyrf-system on /system,
                                  when the loader booted an installed system
  -> persist_init                 /home/root restored from its disk or partition, if any
  -> bootlog_start                the log into ~/.log/boot-N.log, from a task
  -> net_init, sound_init, usb_init, i2c_init   the PCI cards (RTL8168 brought up by a
                                  task); HD Audio; xHCI and its devices; the touchpad's task
  -> ioapic_init                  every pin masked until a driver opens it
  -> term_init                    the framebuffer becomes a 105x31 grid of 12x24 cells
  -> ps2kbd_init, ps2mouse_init, serial_input_init   IRQ 1, 12 and 4
  -> serial_tx_start              serial output through a ring and a writer task
  -> gui_init                     fonts, wallpaper, the terminal into a window;
                                  the "desktop" task
  -> sched_create("shell"), sched_exit()
idle: frees ended tasks; hlt
```

## The clock

Three hardware clocks, each used for what it is good at
([`kernel/time/timer.c`](kernel/time/timer.c)):

| clock | frequency | cost to read | role |
| --- | --- | --- | --- |
| HPET | published, in femtoseconds | slow (MMIO) | the ruler |
| TSC | unknown, measured | one instruction | every timestamp |
| LAPIC timer | unknown, measured | — | the tick interrupt |

The PIT is the fallback ruler when the firmware publishes no HPET, as the
research document's decision 3 specified. It is tested with
`-machine q35,hpet=off`.

- **Median of five.** A single 10 ms window can land on a moment when
  something else stole time. The spread of the five is logged, so the
  calibration states how far it can be trusted.
- **Every tick is measured.** The handler's first instruction reads the TSC,
  and three histograms are kept:
  - the interval since the previous tick
  - its distance from the nominal millisecond, which is the jitter
  - the handler's own length

  A tick more than 10% off is counted as late (feature 4, step 7).
- **Lost ticks are counted exactly.** The APIC remembers one pending
  interrupt, not how many, so two ticks due while interrupts are closed arrive
  as one. The intervals between handler runs do not show that reliably: a
  handler that is always 0.4 periods late sees ordinary-looking intervals
  and still loses ticks. The time each tick was *due* does show it, and the
  handler reads that off the LAPIC timer's current count. Due times are whole
  periods apart however late the handler runs.
- **The timeline catches up.** Because that count is exact, the tick count
  moves on by the lost ticks too, so sleeps, periods and uptime keep step with
  real time even on a host that drops interrupts. Under WHPX that is up to 15%
  of them in a session, and before this, `sleep 5000` took 6.2 s.
  - The task that was running is charged for the skipped ticks, so CPU shares
    still add up.
  - The sleep wheel sweeps every slot the timeline passed over.
  - `clock` shows the ticks taken and the ticks caught up, and `bench` counts
    only delivered interrupts, because that is what it measures. On real
    hardware nothing is caught up.
- **No division on the hot path.** Cycles become nanoseconds through a 32.32
  fixed-point multiplier. Measurements stay in raw cycles and are converted
  only when shown.
- **The timer outranks the devices.** It sits at vector 0xE0, above every
  device vector, because the local APIC delivers the highest pending vector
  first. When a keystroke and a tick arrive together, the tick goes first.
- **Wall-clock time** comes from the CMOS RTC, read once at boot. After that
  it is boot time plus TSC uptime.

## The scheduler

Preemptive, fixed priorities, bounded in time
([`kernel/sched/sched.c`](kernel/sched/sched.c)), the policy that section 1.2
and feature 4 of the research document settled on:

- **32 priority levels.** A ready task always runs before any ready task of
  lower priority, and preempts it immediately, not at the next tick.
- **O(1) selection.** There is one FIFO per level, plus a 32-bit mask of the
  non-empty levels. The next task is the highest bit of the mask, then the
  head of that queue: the same few instructions with two tasks or two hundred.
  Tasks of equal priority take turns, one tick each.
- **A timing wheel for sleepers.** It has 256 slots by wake-up tick, so a tick
  looks into one slot, and tasks due at other times cost it nothing.
- **Periods with deadlines.** `sched_set_period()` / `sched_wait_period()` are
  for a task that works once every so many ticks, like a frame of a game. A
  task that calls in late is told how many periods it missed, and the
  schedule keeps its phase instead of sliding. The shell's `rt` task is built
  on these.
- **Blocking with a timeout.** `sched_wait()` is race-free by contract: it is
  called with interrupts off, after the caller has checked its condition, so
  an interrupt that makes the condition true cannot fall between the check and
  the sleep. `sched_wake_all()` can be called from an interrupt handler, and a
  woken task of higher priority runs on the way out of it. The input queue and
  the serial writer are built on these.
- **Stacks from the heap, each with an unmapped guard page below it.** A stack
  overflow ends in the double fault handler, on its own IST stack, instead of
  in someone else's memory. Every stack is filled with a pattern when it is
  made, so `ps` can show its high-water mark.
- **Preemption off without interrupts off.** `sched_preempt_disable()` holds
  off switches while the tick keeps coming on time. The allocators use it,
  because their work is too long to delay a tick for.
- **`sched_kill()`, and a snapshot of every task** (state, CPU share,
  switches, stack used), for `ps`, `top` and `kill`.

**The context switch is one `mov`.** Every interrupt from vector 32 up goes
through one assembly path in [`isr.asm`](kernel/arch/x86_64/isr.asm):

1. push the fifteen registers
2. call `interrupt_dispatch`
3. load RSP from the value it returns
4. pop, and `iretq`

Usually the returned frame is the one just pushed. When the scheduler
switches, it is the frame another task left on its own stack the last time it
was interrupted. So every task that is not running is, by construction,
parked inside an interrupt frame, and resuming any of them is the same code.
A task that gives up the CPU voluntarily (to sleep, block or yield) does it
with `int $0x81`, the same path again. A new task gets a first frame built by
hand in `sched_create`, so its first instruction is entered with an `iretq`
too.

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
- **USB keyboards and mice** work as well, for machines with no PS/2 at all
  ([`kernel/dev/xhci.c`](kernel/dev/xhci.c)). The xHCI controller is taken
  from the firmware, its ports reset, and each HID device given a slot, an
  address and an interrupt endpoint. A keyboard's boot reports become the
  PS/2 scancodes those keys would have sent, fed to the same decoder, so
  there is one keymap and one Caps Lock for both. A held key repeats after
  half a second, thirty times a second. Mice report movement; QEMU's tablet
  reports an absolute position. Devices can be plugged in and pulled out
  while it runs, and `usb` lists them. It is polled every 2 ms, like the disk
  and the network card. Hubs are not followed yet, so a keyboard behind one
  is not seen. Other devices go to class drivers: phones and Ethernet
  dongles become network cards ([real hardware](#real-hardware-a-laptop)).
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
| look | `theme`, `font`, `prompt`, `plugin`, `colors`, `glyphs`, `cursor`, `pattern` (POC 1's test pattern) |
| system | `fetch` (with the logo), `uptime`, `date`, `cal`, `clock`, `cpu`, `mem`, `lspci`, `hwinfo`, `dmesg`, `usb`, `reboot`, `shutdown` |
| scheduler | `ps`, `top` (a live monitor), `spin`, `rt`, `kill`, `stats`, `bench`, `sleep` |
| files | `ls` (icons, colours, `-l`), `cd`, `pwd`, `cat`, `mkdir`, `rm`, `cp`, `mv`, `tree`, `find`, `stat`, `du`, `df`, `sync`, `source`, `edit` (a full-screen editor) |
| desktop | `desktop on` or `off`, `open` (an app, a folder, a file: `open .`), `wallpaper`, `notify` |
| fun | `banner` (big text drawn from the font), `life` (Conway's Game of Life in Braille), `bigclock` (the time, a screen tall) |

`help` lists them with a line each, and `help <command>` gives the details.
Output redirects to files (`>`, `>>`, `<`), `~` is the home directory, Tab
completes paths, and `~/.nyshrc` runs at start-up.

## Files

[`kernel/fs/`](kernel/fs/) is a small VFS: a node type, a table of operations
per filesystem, mounts, and a recursive lock that sleeps rather than spins.
`/` is a ramfs. The bootloader loads `initrd.tar` from the ESP alongside the
kernel - [`rootfs/`](rootfs/) at build time, as a ustar archive - and the
kernel unpacks it into `/`: the shell's start-up files, a home directory with
notes and sample code, and the desktop's fonts.

**Keeping the home directory.** With `make run` the machine has a second
disk, `home.img`, and [`kernel/dev/ahci.c`](kernel/dev/ahci.c) finds it on
the SATA controller. It is a FAT32 volume across the whole disk
([`kernel/fs/fat32.c`](kernel/fs/fat32.c)), mounted on `/home/root`
([`kernel/fs/persist.c`](kernel/fs/persist.c)). The first boot finds the
image blank, formats it, and copies the initrd's home onto it. After that
every change is on the disk when the call that made it returns.

The driver reads the directory tree into memory once, at mount, so looking
names up and listing directories never touch the disk. File contents are
read and written on the disk as they are asked for. The whole FAT is in
memory too, half a MiB for 64 MiB, and the sectors a change touched go back
to both copies before the call returns. Writes are ordered so that a crash
leaves at worst a lost cluster, never a file that names a free one: the FAT
goes before the entry pointing into it when a file grows, and the entry
before the FAT when it shrinks. Names are VFAT long names, each with the
8.3 name FAT needs beside it. Lookups match case first and then ignore it,
as FAT does. Times are UTC.

The image opens on the host as it is: `python tools/homefs.py home.img ls
-R`, `cat` or `get DIR`, or mtools (`mdir -i home.img ::`), or a loop mount.
Linux's `fsck.fat` finds it clean. A disk in the format this kernel used
before, ustar snapshots behind a `NYRFHOME` superblock, is read once and
converted. A disk with a partition table is never chosen this way: an
installed nyrf keeps its home on a partition of its own, nyrf-home (see
[Installing](#installing)). Delete `home.img` for a home directory as the
initrd has it.

**NVMe drives** count as disks too ([`kernel/dev/nvme.c`](kernel/dev/nvme.c)),
since a laptop of today has no SATA. The controller is found on PCI and
reset. It gets an admin queue pair, and Identify tells its model and
namespaces. Each namespace with 512-byte sectors joins the AHCI disks in one
list; one with 4 KiB sectors is listed and left alone. One I/O queue pair,
made on the admin queue, carries reads and writes of up to 64 KiB, through
the driver's own pages named in a PRP list. Like the AHCI driver it polls,
watching each completion's phase bit. The same rule picks the home disk:
an NVMe drive with a FAT32 volume across it, or a blank one, which is
formatted. A drive with a partition table, such as one with Windows on it,
is written only inside nyrf's own partitions. Tested in QEMU (`-device nvme`): a blank 64 MiB drive
was formatted and given the home on the first boot. On the next boot it was
mounted again, and a note and a 1 MB song copied to it read back. The image
opens on the host with `homefs.py`, every byte in place.

**Archives** ([`cmd_archive.c`](kernel/shell/cmd_archive.c)), so files travel
to and from other computers in the shapes they already come in: `gzip` and
`gunzip`, `tar -c|t|x[z]f` (ustar, gzipped with `z`, recognised by its magic
on the way in either way), and `zip` and `unzip [-l] [-d dir]`, which
deflate where that is smaller, store where not, and check every CRC.
Folders are taken whole. Unpacking refuses absolute names and any `..`, so
no archive can write outside where it is unpacked. Checked both ways
against Python's zipfile, tarfile and gzip: what nyrf makes opens there
byte for byte, what they make unpacks here, and a zip whose entry was
`../../evil.txt` leaves that entry out.

## Installing

nyrf installs beside Windows and Linux on a laptop's own disk, boots from a
menu of its own, and updates itself. [`../INSTALL.md`](../INSTALL.md) is the
guide for a person; this is how it works. The rule all of it follows: on a
disk that holds other systems, nyrf writes only inside its own two
partitions, and refuses rather than guesses.

```
GPT disk
  EFI system partition   \EFI\nyrf\nyrfboot.efi: the loader, the one file nyrf adds there
  ... Windows, recovery, XBOOTLDR, Linux: never written
  nyrf-system   FAT32    \system\boot.cfg; \system\a\ and \system\b\, each
                         kernel.elf, initrd.tar and manifest.txt: two "slots"
  nyrf-home     FAT32    the home directory, /home/root
```

Both of nyrf's partitions are of type Microsoft basic data, so Windows reads
them too, and each is known by its GPT name or its FAT label (Windows'
tools cannot set the first). nyrf-system has the GPT attribute that keeps
Windows from giving it a drive letter. The development layout is unchanged:
`\kernel.elf` beside the loader on `build/esp`, the home on `home.img`, and
`make run`, `make check` and `tools/drive.py` work as they did.

**Partitions** ([`kernel/dev/part.c`](kernel/dev/part.c)). Every disk's table
is read at boot. GPT's header and entry array are each checked by their
CRC-32, and the backup at the end of the disk is read when the primary fails
- after which nothing is written to that disk at all. Entries must lie in
the usable area and must not overlap; one that does not makes the disk one
nyrf does not understand, which it never writes. MBR tables are read for the
listing. What a partition holds is guessed from its first sectors, as blkid
does: FAT32 with its label, NTFS, BitLocker, exFAT, ext4, btrfs, LUKS, swap.
A partition is a block device, a base and a length (`blkdev_t`, `part_read`,
`part_write`), and nothing outside it can be reached through it. The FAT32
driver now mounts any number of volumes, on partitions or on whole disks,
each node knowing its own, and a volume can be made read-only.

The guarantee is one check in `disk_write()`, the place every write to every
disk passes: on a disk with a partition table, a write is refused - and
logged - unless it lies wholly inside a partition opened for writing, and
only two callers ever open one: `persist.c` for nyrf-home and `sysvol.c` for
nyrf-system, each found by name, of the basic data type, holding FAT32, on a
disk whose table checks out. Two partitions with the same name are a reason
to use neither. A blank disk is formatted for a home only in the development
layout, only when it has no table, and not when the backup GPT is still
there at its end. `disks` (or `lsblk`; `-v` for GUIDs and sectors) lists all
of it, and says which partitions nyrf writes.

**The loader** ([`boot/system.c`](boot/system.c), [`boot/menu.c`](boot/menu.c)).
The same `BOOTX64.EFI`, installed as `\EFI\nyrf\nyrfboot.efi`, looks on every
FAT volume the firmware can read for `\system\boot.cfg`, preferring the one
on its own disk (by the device path before the volume's hard drive node), and
falls back to `\kernel.elf` beside itself. `boot.cfg` is lines of key=value,
the same ones the kernel reads:

```
default=a      the slot that boots
try=b          a slot an update asked to try; - for none
tries=1        boots of it left
failed=-       a slot whose try never came up, for update status
timeout=3      seconds the loader waits for a key
entry=nyrf     what boots when nobody presses one: nyrf, or another loader's path
```

A slot is fit to boot only when its `manifest.txt` names its `kernel.elf` and
`initrd.tar` and both have the size and SHA-256 it gives ([`boot/sha256.c`](boot/sha256.c));
the loader checks them before every boot. A try is counted down in `boot.cfg`
before it boots, and if that cannot be written it is not tried at all, so a
kernel that hangs gets no second go. A try whose count is used up was never
confirmed: it is marked failed and the default boots. A slot that fails its
check is skipped for the other, and the kernel is told that it fell back.
The kernel learns all of it from four fields at the end of `boot_info_t`,
trusted only behind a magic word of their own, since an update can bring a
kernel newer than the loader: the slot, whether this boot is a try, the
system partition's unique GUID (from the hard drive node of its device path),
and the loader's version.

`boot.cfg` is the one file the loader writes, through the firmware's FAT
driver - the way systemd-boot counts its tries - and only on the system
partition. It is written over in place, at least 512 bytes and never shorter
than it was, so no cluster is freed or allocated; the kernel writes it the
same way.

The menu is text on the firmware's console: a countdown in which any key
opens it, then nyrf's current and previous slots, every other system's
loader found on a FAT volume - Windows Boot Manager, systemd-boot, a shim or
a GRUB in any `\EFI\<name>\` - and the firmware's own settings, when
OsIndicationsSupported offers them. Another loader is started as the
firmware would start it, LoadImage on a device path built from its volume's,
then StartImage, with the five-minute watchdog armed as the specification
asks; if it returns, the menu comes back. D makes an entry the default.

![The boot menu, opened during the countdown, in QEMU with OVMF](boot-menu.png)

**Updates** ([`kernel/shell/cmd_update.c`](kernel/shell/cmd_update.c),
[`kernel/fs/sysvol.c`](kernel/fs/sysvol.c)). The kernel mounts nyrf-system's
`\system` on `/system`, read-only. `update` fetches a manifest - by default
the latest GitHub release's, or `channel=` in `~/.config/update` or
`boot.cfg` - with `http_request()`, which follows GitHub's redirects, and
requires a certificate that checks out (`--insecure` to accept one that does
not). Then, in an order that leaves the system bootable if it stops at any
point:

1. every file is downloaded into memory and checked against the manifest's
   size and SHA-256; nothing is written before all of them match;
2. the slot that is not running loses its manifest, so the loader will not
   boot it half-written;
3. its files are written, a bar showing the progress, then read back from
   the disk and hashed again;
4. its manifest is written, and `boot.cfg` is told to try it once.

The slot written is never the default and never the one running; when the
running one was picked by hand from the menu, update refuses. A release's
manifest also names its own download URL (`base`), so a release published
halfway through a download cannot mix two versions. After the reboot the
loader counts the try and boots it; once its desktop has been up for five
seconds, a task (`boot-ok`) makes it the default. `update status` shows both
slots and what `boot.cfg` will do, `update check` compares versions, `update
--from DIR|URL` installs from a folder (a release unpacked into the home) or
another server, and `update rollback` cancels an update waiting for its
reboot, or makes the other slot the default again once its files are checked.
In the development layout update refuses: there is no slot to write. The
version is compiled into the kernel and the loader (`make VERSION=`, by
default `git describe`), and shown by `update status` and About.

**Releases.** `make dist` leaves in `dist/` the kernel, the initrd, the
loader, `manifest.txt` and `nyrf-usb.img`, a GPT disk laid out as an install
is, to flash onto a USB stick - its home with the built-in packages
installed (Packages, above). [`tools/nyrfimg.py`](tools/nyrfimg.py) builds
it, and reads, writes and checksums such images, with nothing but Python: no
parted, no mtools, no root, the same on Windows and on GitHub's runners. The
volumes it makes are FAT32 as Windows makes them, and Linux's `fsck.fat`
finds them clean. [`.github/workflows/release.yml`](../.github/workflows/release.yml)
runs `make TOOLCHAIN=clang dist` for a pushed tag `v*` and attaches the
result to the release: `git tag v0.1.0 && git push --tags` is the whole
procedure. The clang build was run as the workflow runs it, in a Fedora with
clang 21 and lld, from a clean copy of the tree.

**Installers.** [`tools/install-windows.ps1`](tools/install-windows.ps1)
checks, before it changes anything: elevation, UEFI, GPT, 512-byte sectors,
no Intel RST/VMD in the way, Secure Boot off (`Confirm-SecureBootUEFI`),
BitLocker off on every volume (`Get-BitLockerVolume`, else `manage-bde`),
nyrf not there already, the release's every file against its manifest, and
room to shrink C: and still keep 10 GB free (`Get-PartitionSupportedSize`).
It shows the disk and the plan, asks for YES, keeps a copy of the BCD, then
shrinks with `Resize-Partition`, makes the two partitions at offsets it
computed and checked against the next partition, formats them, copies and
hashes the system, mounts the ESP (`mountvol /S`) for the loader, and adds a
firmware boot entry the way rEFInd's documentation does (`bcdedit /copy
{bootmgr}`, `/set path`, `{fwbootmgr} displayorder`, last unless `-First`).
It offers to turn off Fast Startup, and records what it did for
[`tools/uninstall-windows.ps1`](tools/uninstall-windows.ps1), which removes
the entry and the loader, and the partitions only when asked twice.
`-WhatIf` prints every step and command and changes nothing.
[`tools/install-linux.sh`](tools/install-linux.sh) does the same with
`sfdisk`, `mkfs.fat` and `efibootmgr`, into unallocated space only, also
naming the partitions in the GPT and adding nyrf to systemd-boot's menu when
that is what boots. Given an image file instead of a disk, it writes the
volumes with mtools and makes no boot entry, which is how it is tested
without root.

**Tested.** `make check-install` ([`tools/installtest.py`](tools/installtest.py))
builds three versions, the third with a kernel that faults at boot, and a disk
laid out as the laptop's: ESP with stand-ins for Windows Boot Manager,
systemd-boot and Fedora's shim and GRUB ([`tools/fakeboot.c`](tools/fakeboot.c)),
MSR, Windows (NTFS), nyrf-system and nyrf-home in the space after it as
entries 7 and 8, then recovery, XBOOTLDR and Linux. One QEMU session after
another, under OVMF: the menu opened with a key, Windows started from it and
returning, nyrf started, a file written to the home; that file still there
after a reboot, an update fetched over HTTP from the host, tried on the next
boot and confirmed by the desktop; a good update whose kernel was then
damaged on the disk, refused by the loader for the slot before; the faulting
kernel, whose one try is spent, so that after a reset the loader goes back by
itself; and the same disk booted as an NVMe drive. After every session, every
partition that is not nyrf's - the ESP among them - and every sector outside
the partitions is checked to be byte for byte what it was. All 24 checks
pass. The logs and screenshots are left in `build/itest/`; the menu above is
one of them. Linux's `fsck.fat` finds nyrf's volumes clean afterwards,
written as they were by `nyrfimg.py`, by nyrf's FAT32 driver and by the
firmware's.

Not tested on real hardware yet: the HP firmware's handling of the boot
entry and of writes to `boot.cfg`, its console for the menu, the Realtek
network card behind `update`, and the installers against a real disk - the
Windows one has been run in `-WhatIf` and checked by PowerShell's parser,
the Linux one run for real against an image file in WSL, whose result then
booted in QEMU.

## Programs

Programs run in ring 3, each in an address space of its own
([`kernel/proc/proc.c`](kernel/proc/proc.c)). They are static ELF64
executables, built from [`userland/`](userland/) with the kernel's own
compiler against a small libc of ours (system calls, strings, `printf`,
`malloc`, line input), and put in the initrd's `/bin` - or built on nyrf
itself by cc. The shell runs one when a command is not a builtin: `hello`,
or a path like `./a.out`.

- **Address spaces.** Every process has its own lower half and shares the
  kernel's upper half, whose PML4 entries are all made at boot, so a
  mapping the kernel adds later reaches every space. The scheduler loads
  CR3 when it switches between spaces and points the TSS's `rsp0` at the
  task's own kernel stack. Code pages are never writable, data pages
  never executable, and a
  segment asking to be both is refused.
- **System calls** go through `int 0x80`: exit, write, read, open, close,
  getpid, time, sleep, uptime, sbrk, readdir, getcwd, yield, getkey,
  sysinfo, spawn, wait, termsize, isatty, stat, unlink, mkdir, rename,
  lseek and chdir, and the window and sound calls below. Every pointer a program passes is checked, page by page, against
  its own page tables before the kernel reads or writes through it. A call
  runs with interrupts on and may block like kernel code, and calls skip
  the interrupt handlers' timing.
- **Faults end the program, not the machine.** A null pointer, a read of
  kernel memory, a write over its own code or a division by zero prints
  what happened and where, the shell gets 128 + the signal number, and
  everything else goes on. Ctrl+C on the program's terminal ends it at its
  next system call or interrupt, so a busy loop stops too.
- **In pipes, like the builtins.** A program can be any stage of a pipe,
  take `< file`, give `> file`, or be inside `$( )`. Its output is captured
  as a builtin's is, and the text before it becomes its fd 0, with the
  colours taken out and given a line to a read as the terminal gives them.
  `isatty(0)` tells a program which it has, so `calc` prompts a person but
  not a pipe. `help | words`, `echo '2^10' | calc`, `calc < sums | words`
  and `echo $(calc 6*7)` all work. Like the builtins' pipes, the stages run
  one after another, each one's output collected whole (up to 64 KiB)
  before the next begins. That is a capture, not a stream.
- **Scripts.** A file that starts `#!interpreter [argument]` runs as the
  interpreter with the argument, the script's path and its own arguments,
  as on Unix: `spawn()` does it, so the shell and programs that start
  programs get it alike. An interpreter without a `/` is in `/bin`.
  `#!/bin/cc -run` makes a C file a program.
- **Programs start programs.** `spawn(path, argv)` starts another beside
  the one that asks, with a name looked for along the path (`/bin`, then
  `~/.local/bin`). `wait(pid, &status)` waits for one, or for any. A program and the ones it started are a group:
  they share the terminal, Ctrl+C ends them all, and a program's end waits
  for those it did not wait for itself.
- **Floating point.** Programs are built with SSE2, and each has its own x87
  and SSE registers, FXSAVE's 512 bytes, kept by the scheduler. The kernel
  never uses those registers (it is built `-mgeneral-regs-only`), so a CPU's
  registers hold the last program that ran there for as long as no other
  does. A program's registers are saved when it leaves a CPU and loaded
  when it comes to one, unless that CPU still holds its latest. A system
  call's trip to CPU 0 and back costs one FXSAVE (2.07 µs a call, as
  before). The libc's `printf` has `%f`, `%e` and `%g`, and
  [`userland/lib/math.c`](userland/lib/math.c) has sqrt, exp, log, pow, the
  trigonometric and hyperbolic functions and strtod. Each reduces its
  argument to a small range where a short series is exact, then builds the
  answer back up. `fputest` fills every SSE register, two x87 registers and
  its own rounding mode, spins while its copies share the CPUs, and reads
  them back. Seven programs on three workers, about 220 rounds each, came
  back with nothing changed. It checks the library's identities too.
- **What is in /bin**: `hello`, `sysinfo`, `primes [n]` (a sieve: 148933
  primes below two million in 5 ms), `guess` (reads lines), `words file...`,
  `dirtree [dir]`, `snake` (keys as they come, drawn with escapes),
  `sysbench` (what a system call costs), `fault [null|kernel|div|code]`,
  `calc [expression]` (doubles: `calc 2*pi*sqrt(2)`, or a line at a time),
  `mandel [x y zoom]` (the Mandelbrot set in colour, two pixels to a
  character), `fputest [copies [seconds]]`, `fstest` (each file call,
  tried and checked), `windemo`, `outbound`, and for programming `cc`, `c` (C a
  line at a time), `make`, `as`, `python` (also `py`) and `lua`.
- **Line editing.** `readline()` on the terminal edits the line itself
  ([`readline.c`](userland/lib/readline.c)): Left, Right, Home, End,
  Backspace, Delete, Ctrl+U, Ctrl+K and Ctrl+W, Tab as four spaces, and Up
  and Down for the lines entered before. It reads keys one at a time and
  draws only from the cursor rightwards, so it needs to know nothing of the
  prompt. From a pipe or a file it reads as before. `calc`, `guess`,
  Python's `input()` and both interpreters' prompts have it.

### Windows of their own

A program can open a window on the desktop and draw it itself
([`userwin.c`](kernel/gui/userwin.c), [`<gui.h>`](userland/include/gui.h)).
`win_open()` maps a buffer the size of the screen into the program; it
draws with plain stores, and `win_present()` shows a rectangle of it. The
kernel copies those rows into the window's content a few at a time, with
preemption held back and the window looked up again each time, so a window
the person closed meanwhile is never written to. Opening, closing and
titles go through the desktop's request queue, because only the desktop's
task touches a window; events come back through a ring per window: keys
pressed and released, the pointer, the wheel, a new size, focus, the close
button. `key_held('w')` says what a game wants to know, and Shift, which
sends no event of its own, is asked for with `win_mods()`. Text is drawn by
the kernel into the program's pixels, in the desktop's TrueType font, and a
program may have the sound card's stream, 48 kHz stereo, while the Music
app does not. A buffer stays mapped for the program's life and is taken out
of its page tables when it ends: unmapping it earlier could leave another
CPU, where the program ran, a stale way to pages the kernel had reused.

Programs the desktop can start are named by `.app` files - `name=`,
`summary=`, `exec=`, `icon=` (a PNG), `category=` - in
`/usr/share/applications` or `~/.local/share/applications`
([`entries.c`](kernel/gui/entries.c)). The launcher lists them with their
icons, `open <name>` starts one, and the dock shows a program's window with
its own picture. A program started this way is the desktop's: it reads no
keyboard queue (its window has the keys), Ctrl+C in a terminal does not
reach it, its output goes to the serial log, and it frees itself when it
ends. `windemo` tries all of it: a plasma drawn a pixel at a time at 60
frames a second, text, a dot that follows the pointer, a chirp on a click.

Programs of more than one file live in `userland/apps/<name>/`, every `.c`
there linked into `/bin/<name>`.

### Packages: `pkg`

Programs that are not in the initrd come as packages
([`kernel/lib/pkg.c`](kernel/lib/pkg.c), the format in
[`include/kernel/pkg.h`](include/kernel/pkg.h)), installed under
`~/.local` - on the home disk, since `/` is a RAM filesystem made again
from the initrd at every boot.
- **A package** is `name-version.npk`: a gzipped ustar archive of `PKG`
  (key=value lines: name, title, version, summary, description, category,
  exec, terminal, depends) and the files it installs by their paths under
  the prefix: `bin/<prog>`, `share/<name>/icon.png`, and
  `share/applications/<name>.app`, the entry the launcher reads (name,
  summary, exec, icon, category, and terminal=1 for a program that wants a
  terminal).
- **A repository** is an index, `packages.txt`: a stanza of key=value lines
  a package - the same fields, and size, download, sha256, and url and icon
  relative to the index. The sources are the lines of
  `~/.config/pkg/sources`; with no such file, the one source is this
  project's latest release on GitHub,
  `https://github.com/netanelyan/nyrf-os/releases/latest/download/packages.txt`.
- **Built in.** The packages the build makes also come with nyrf, in the
  initrd at `/usr/share/packages` - `packages.txt` and its `.npk` files -
  offered after every source's (a source's copy of the same version is
  the one taken), with `file:` addresses read where they lie, so they
  install with no network, checked by SHA-256 as any other. They are also
  installed in the initrd's home, which is the home of a development
  boot and what a new home disk is given, and `make dist` installs them
  into the stick's nyrf-home (`nyrfimg.py usb --packages`), each with the
  record `pkg` would write: Calc, Fortune, Guess, Mandelbrot and Snake are
  apps from the first start, and can be removed and upgraded.
- **Installing** downloads the `.npk` whole, checks its SHA-256 against the
  index before anything is unpacked, gunzips it, and walks the archive. A
  name that is absolute or climbs with `..` is refused, so a package can
  only write under `~/.local`. What it depends on is installed first. Each
  installed package has a record in `~/.local/var/pkg/installed/<name>`:
  its fields and a `file=` line for every file it put down. Removing reads
  the record back, so removing and upgrading are exact; an upgrade removes
  the old files, then installs the new.
- **`pkg`**: `update` (every source's index again), `search [words]`,
  `info name`, `install name...` or `install ./file.npk`, `remove name...`,
  `upgrade`, `list [--installed]`, `source [add|remove url]`, with a
  progress bar for downloading, unpacking and removing, and Ctrl+C to stop
  a download.
- **The path.** A name without `/` is looked for along `/bin`, then
  `~/.local/bin` (`$PATH`; `export PATH=...` changes it), by the shell, by
  `spawn()`, by the highlighting and by Tab.

**Making packages.** A package is declared by a directory
[`packages/<name>/`](packages/): its `PKG`, with `bin=` naming the
programs of `/bin` it carries, and optionally `src/<prog>.c` for programs
of its own (built like userland's), `files/` for `share/<name>/`, and an
`icon.png` - or `icon=` naming a drawing of
[`tools/pkgicons.py`](tools/pkgicons.py), which draws them in the
desktop's style. `make TOOLCHAIN=zig packages` builds them all with
[`tools/mkpkg.py`](tools/mkpkg.py) into `dist/packages/`: an `.npk` each,
its icon beside it, and `packages.txt`. A release uploads that directory
whole. The archives are the same bytes for the same input. Five samples
ship: snake, guess, calc, mandel, and fortune, whose program is in no
`/bin` and so shows the path at work. Tested against `python -m
http.server` over `dist/packages` from the host (`pkg source add
http://10.0.2.2:PORT/packages.txt`): update, search, install with its
hash checked, the program run by name, info, list, remove, upgrade to a
version built with `--set name:version=...`.

### cc: C, compiled on nyrf

[`userland/bin/cc.c`](userland/bin/cc.c) and its passes in
[`userland/bin/cc/`](userland/bin/cc/) are a C compiler that runs on nyrf
and makes programs for it: `cc hello.c && ./hello`, `cc -run hello.c`, or
`#!/bin/cc -run` at the top of a C file that is then run by its name. It
takes C11 without its optional parts - no complex numbers, atomics or
threads - and without variable-length arrays:
- every integer type, `_Bool`, `float` and `double` (SSE2; `long double` is
  `double`), pointers, arrays, enums, typedefs and function pointers;
- structs and unions passed, returned and assigned by value, bit-fields,
  anonymous members, flexible array members;
- initialisers with designators (`.x = 1`, `[3] = 2`, `[1 ... 5] = 0`),
  braces left out where C lets them be, and compound literals;
- `_Generic`, `_Static_assert`, `_Alignof`, `_Alignas`, `typeof`,
  `__func__`, variadic functions with `stdarg.h`, `setjmp`;
- from GNU C, statement expressions, case ranges, `?:` with nothing
  between, `__attribute__((packed))` and the `__builtin_` functions a C
  library needs.

The preprocessor has `#include` (the file's folder, `-I`, then
`/usr/include`), `#pragma once`, macros with `#`, `##`, `__VA_ARGS__` and
`__VA_OPT__`, `#if` with `defined` and `__has_include`, `#elif`, `#error`,
`#warning`, `#line`, and `__FILE__`, `__LINE__`, `__DATE__`, `__TIME__`,
`__COUNTER__`.

It works in passes, a file of `cc/` each:
- **Tokens** ([`lex.c`](userland/bin/cc/lex.c)), each with its place.
  Numbers are worked out exactly: a floating constant, decimal or hex,
  becomes the nearest double by big-integer arithmetic, so `0.1` is the
  bits gcc makes of it.
- **The preprocessor** ([`pp.c`](userland/bin/cc/pp.c)). Each token carries
  the macros it came out of, so none expands inside itself, and the place
  the macro was used, which is where a message about it points.
- **A parser** ([`parse.c`](userland/bin/cc/parse.c),
  [`init.c`](userland/bin/cc/init.c)) builds a typed tree, with C's
  conversions put into it as casts ([`type.c`](userland/bin/cc/type.c)).
- **Code** ([`gen.c`](userland/bin/cc/gen.c)): the tree straight into x86-64
  machine code through a small encoder of ModRM, SIB and REX - no
  assembler. A value is worked out into `rax`, or `xmm0` if it is floating;
  a binary operator's left side waits on the stack, unless the right is a
  constant or a variable, which go straight to `rcx` or `xmm1`; a condition
  jumps on its comparison's flags.
- **Objects and the ELF file** ([`object.c`](userland/bin/cc/object.c),
  [`link.c`](userland/bin/cc/link.c)). A compile makes an object - code,
  constants, data, symbols, relocations - which `cc -c` writes to a file in
  a format of cc's own and `cc a.o b.o` links. Only what `main` can reach
  is kept, so a program carries the part of the library it uses.

The calling convention is cc's own, the same in every function a program
has, since cc compiles them all: every argument is pushed, right to left,
in slots of eight bytes, a struct in as many as it needs; integers and
pointers come back in `rax`, `float` and `double` in `xmm0`, and a struct
through a pointer the caller pushes last. A `va_list` is then a pointer
walking the slots.

**Messages** are the shape editors read: `file:line:col: error: what`,
then the line with a caret under the place, in colour on a terminal.
After an error the parser goes back to the statement or declaration it
was in, skips to the next `;` or `}` at that depth and carries on, so a run
reports up to twenty; names that are not declared get a "did you mean".
Warnings catch a call to a function never declared, the end of a function
that can be reached without its value, a pointer made from an integer,
pointers to different things mixed, `printf` and `scanf` conversions
against their arguments, and with `-Wall` an assignment used as a
condition, variables never used and values thrown away; warnings about
`/usr/include` and the library are left out. `-w`, `-Werror`,
`-fsyntax-only` (messages, nothing made) and `-fdiagnostics-file=path` (the
messages into a file, since nyrf has no pipes for an editor to read them
through). The exit status is 1 after an error.

**The C library** cc links is [`/usr/lib/nyrf/`](rootfs/usr/lib/nyrf/),
compiled with each program in the C cc takes, with its headers in
[`/usr/include`](rootfs/usr/include/): stdio with `FILE`s that have buffers
(stdout a line at a time, and emptied before the program reads, waits or
ends), `printf` and `scanf` and their family - `%f`, `%e`, `%g` and `%a`
exact, the digits glibc prints - `fopen`, `fseek`, `getline` and the rest;
stdlib (`malloc`, `qsort` as introsort, `bsearch`, `strtol`, `strtod`
exact, `atexit`, an environment `setenv` fills); all of `string.h` and
`ctype.h`; `math.h`; `time.h` (UTC); `errno.h`, `assert.h`, `setjmp.h`,
`signal.h` (handlers kept and raised by hand), `limits.h`, `float.h`,
`stdint.h`, `inttypes.h`, `stdbool.h`, `stdarg.h`. nyrf's own calls are in
[`nyrf.h`](rootfs/usr/include/nyrf.h), as `__syscall(n, ...)`, which
becomes `int 0x80`.

cc builds itself: [`/usr/src/cc.c`](userland/bin/cc.c) compiled by cc is a
compiler that compiles it again to the same bytes. The sources of `/bin`'s
programs that cc can build are in `/usr/src` - every one now but
`fputest`, which has inline assembly - and `calc` and `mandel` print what
clang's builds print, to the digit. On nyrf under WHPX, cctest compiles
in 39 ms and cc compiles itself in 423 ms. cc does not optimise: `primes
2000000` runs in 48 ms against clang's 31, and `mandel`, all doubles, in
40 ms against 6.7.

### c: the C shell

[`userland/bin/c.c`](userland/bin/c.c) is C a line at a time:

```
c> int x = 6 * 7;
c> x
(int) 42
c> double d = 0.1;
c> d * 3
(double) 0.30000000000000004
c> char *s = strdup("kept on the heap");
c> int sq(int n) {
.      return n * n;
.  }
c> sq(x) + 1
(int) 1765
c> struct point { int x, y; };
c> struct point p = { 3, 4 };
c> p
(struct point) { .x = 3, .y = 4 }
c> s
(char *) "kept on the heap"
```

An entry is a statement, a declaration, a function, a type or an
`#include`; one whose braces are still open goes on to the next line, and
an expression without a `;` shows its value and its type. `:vars`,
`:funcs`, `:types`, `:list`, `:load file.c`, `:save file.c` (the session as
a program), `:reset`, `:time`, `:quit`. The line is edited with the arrows,
Home, End and Ctrl+A/E/K/U/W, and the arrows go through a history kept in
`~/.c_history`. `c -e 'expression'` is one entry, its value printed
plainly, for pipes: `c -e '1 << 20'` prints `1048576`.

cc's passes are linked into `c`, so an entry is compiled in its process,
in a few tens of milliseconds: the session's text, then the entry as the
body of a function, in which a declaration becomes a global and an
assignment that runs once. Each entry is then a program of its own, run as
a child. What keeps the variables from one to the next is the layout: cc
links every entry's program so that each global, each string and the heap
stay at the same address, and the program writes its memory to a file
when it ends and the next one reads it back
([`/usr/lib/nyrf/repl.c`](rootfs/usr/lib/nyrf/repl.c)). So a pointer kept
in a variable, to a string or to something `malloc` gave, still points at
it. What lives outside memory does not carry over: an open `FILE`, and the
code's own addresses when a function is redefined. (nysh's alias `c` for
`clear` is gone; `cls` clears.)

### make and as

[`make`](userland/bin/make.c) reads the common part of POSIX and GNU make:
rules and their recipes, `=`, `:=`, `?=` and `+=`, the automatic variables,
substitution references, pattern rules and the built-in ones (`%.o` from
`%.c` by `cc -c`), `.PHONY`, `include`, the conditionals, and the
functions people use, from `wildcard` and `patsubst` to `foreach`; `-f`,
`-C`, `-n`, `-s`, `-k`, `-B`. nyrf's shell is in the kernel, so a recipe
line is split into words and run with `spawn()`, commands joined by `&&`,
`||` and `;`; `echo`, `rm`, `mkdir`, `cp`, `mv`, `touch`, `cat`, `cd`, `true`
and `false`, which nyrf has as shell builtins and not as programs, are
make's own. [`/usr/src/make-demo`](rootfs/usr/src/make-demo/) is a program
of three files compiled a piece at a time: touch one, and only its object
is made again.

[`as`](userland/bin/as.c) is an x86-64 assembler in Intel syntax, NASM's
directives: labels, sections, `global`, `extern`, `equ`, `db`..`dq`,
`resb`..`resq`, `times`, `align`, expressions with `$` and `$$`, and the
common integer instructions with SSE's scalar ones. It writes cc's objects
and links with cc's linker: `as hello.asm` is a program that starts at
`_start` ([`/usr/src/hello.asm`](rootfs/usr/src/hello.asm)), and `as -c`
gives an object that `cc main.c fns.o` links, its functions taking their
arguments on the stack as cc passes them. `as -l` lists each line's
address and bytes.

### Testing cc

[`/usr/src/tests`](rootfs/usr/src/tests/) holds programs that check cc
and its library, each counting its checks: integers and their conversions,
floating point and `printf`'s digits, structs and bit-fields, initialisers,
the preprocessor, control flow, pointers, `string.h`, stdio, stdlib,
variadic functions, C11's newer parts, everyday idioms (a hash map, a
tree, `container_of`, tables of functions), a program of two files, and
`tools.c`, which runs cc, `as`, `make` and `c` as a person would and checks
their statuses and the files they write. `run.c` - a `#!/bin/cc -run`
script - compiles and runs them all on nyrf: **15 of 15 passed, 749
checks, in under a second**. gcc's builds of the same tests pass the same checks on
Linux, and their output is byte for byte cc's. Every program in `/usr/src`
that `/bin` has was built by cc on nyrf in the same session - cc, `c`,
`make` and `as` among them - and the ones that run without a person ran as
clang's builds do.

On Linux, [`tools/host/`](tools/host/) builds cc and its tools with gcc
(a `nyrf.h` that does nyrf's calls with the host's), and `nyrfemu` runs
what they make: it loads a nyrf program into its own process and answers
each `int 0x80` with the host's calls, caught by a seccomp filter. So the
suite runs there in seconds, against gcc, before it runs on nyrf.

### Outbound: a driving game, and a renderer for it

[`userland/apps/outbound/`](userland/apps/outbound/) is the student's
browser game [Outbound](https://github.com/netanelyan/outbound) ported to
nyrf: an endless procedural road, eight cars, a manual gearbox you can
stall and money-shift, traffic, an autopilot and four kinds of weather.
It is in the launcher (Games), or `outbound` in the shell.

The original is three.js on WebGL; nyrf has no GPU, so the port is the
simulation translated line for line - the road's heading function, the
terrain rings, villages, forest, city and autobahn, the engine as a
rotating inertia against a clutch, the traffic and autopilot rules, every
constant - on a software renderer of its own:

- **Baked light.** Each 180 m chunk is built (over several frames, a few
  milliseconds at a time) into cells of meshes whose vertices carry their
  lit, tone-mapped colour: three.js's Lambert, ACES filmic and sRGB, worked
  out once. A frame is a transform, a fog factor from a table by depth,
  and a scanline fill with a 1/z depth buffer and the pixel-centre rule.
  Cells are culled by sphere and drawn at three levels of detail.
- **What varies by view** is done per frame: the road's sheen (the low sun,
  a wet road's sky, GGX and three's split-sum approximation), the cars'
  paint, glass and chrome, and the sky, which is the original's dome
  shader evaluated on a grid every fourth pixel behind everything drawn.
- **Windows and tiles** are pictures reduced to 31-colour palettes, each
  face given its palette already lit, so the fill looks colours up,
  perspective-correct; far away a face takes the picture's average.
- **The picture** is the window's 16:9 divided by a whole number near the
  quality's target, so scaling it up repeats pixels and is nearly free.
  The HUD is drawn over it in the desktop's TrueType.
- **The sound** is the original's Web Audio graph - three detuned
  band-limited sawtooths through a low-pass that opens with the revs, and
  filtered noise for wind, tyres and a grinding gearbox - a sample at a
  time, about 80 ms ahead of the card.

At the default 960 by 540 window (480 by 270 inside it) a frame's work is
about 10 ms under WHPX, held to 60 frames a second: 3 ms for the world,
0.8 for the cars, 1.1 for paint and decals, 0.8 for the sky, 0.7 for the
HUD's text and 1.6 to present. The quality setting's HIGH, every pixel of
the window, is 16.6 ms. `outbound --bench` drives on the autopilot and
measures it, `--repeat N` draws one frame N times and reports the least;
`--car`, `--road`, `--weather`, `--traffic`, `--manual`, `--autopilot`,
`--cam`, `--quality`, `--at village`, `--seconds`, `--shot` and `--debug`
(or F3) set up a scene without the menu. `host/` builds the same sources
on the development machine and renders frames to PNG.

### Last Ember: a game

[`userland/apps/lastember/`](userland/apps/lastember/) is the student's own
browser game, [Last Ember](https://github.com/netanelyan/lastember), ported
to C as a program with a window of its own: `lastember` in the shell, or Last
Ember in the launcher under Games. Gather and hunt by day, keep the campfire
burning, and hold out against the wolves, lynx and bears that come each
night, more every night, an alpha wolf every fifth; pick a perk at each dawn.
The simulation is the original's, update for update: the same constants
(`data.c` is `data.js`), the same predator path field that walks round walls
and breaks the weakest one, the same seeded generator, so a seed makes the
same island the browser does.

- **Drawing.** The original painted with the browser's canvas and finished
  with a WebGL shader. Here a small Canvas 2D (`canvas.c`: paths, transforms,
  anti-aliased non-zero fills, round-capped strokes, clips) paints the same
  sprites and creatures at the art resolution, about two window pixels to a
  pixel, into layers; `pixel.c` does the shader's work on the CPU - hard
  edges with a dark outline for solid things, ordered dither for see-through
  ones, the night and the firelight in dithered bands - and scales the
  picture up. Walls and other still structures are drawn once into sprites
  of their own: blending is associative, so the pixels are the same.
- **The HUD and menus** were HTML and CSS; they are drawn at the same CSS
  sizes in the game's two pixel fonts, Tiny5 and Jersey 15 (SIL OFL), made
  into bitmaps by [`tools/pixfont2c.py`](tools/pixfont2c.py).
- **Sound** was WebAudio; `audio.c` is its oscillators, biquads, envelopes,
  the howl and the compressor as arithmetic, into the sound card's stream.
- **Controls** are the original's keyboard: WASD or arrows, Shift to sprint,
  Space to roll, J to swing, K to shoot, E to use (and to fish), F to eat, Q
  for a bandage, C and B then 1-0 to craft and build, X to remove, Esc to
  pause, M for the sound. The mouse aims, swings (left), shoots (right) and
  places, and works the panels.
- **Saving.** A run is saved at each dawn and whenever it is paused, in
  `~/.config/lastember/save` - text, and only what changed on the island,
  since the seed makes the rest - so with a home disk Continue carries on
  after a reboot.
- **Testing.** `lastember --start`, `--night`, `--dawn`, `--day N`,
  `--camp` (a built camp and a full pack), `--shore` (at the water with a
  rod), `--seed N`, `--god`, `--speed X`, and `--fps`, which prints where a
  frame's time goes to the serial line. `tools/drive.py` has `keydown:`,
  `keyup:` and `hold:` steps for playing it.

At 1246x612, the window the desktop gives it, a day frame is 6-8 ms of work
and a night with a camp and a pack of wolves 12-14 ms, of which 3-6 ms is
the kernel copying the frame into the window, so it holds 60 frames a
second on an otherwise quiet machine.
### js: JavaScript on nyrf

[`kernel/js/`](kernel/js/) is a JavaScript engine of our own, freestanding:
the same files build into the kernel (for Web) and into `/bin/js`, and
reach the outside world only through a small host interface
([`include/kernel/js.h`](include/kernel/js.h)) - memory, clocks, the time
zone, printing, random bits. A lexer that knows when a `/` starts a
regular expression; a recursive-descent parser to a tree; a resolver that
puts each variable in a slot, or in a box when a closure captures it; a
compiler to a stack bytecode whose stack depth it checks on every path;
and a VM whose calls from JavaScript to JavaScript do not recurse in C, so
deep recursion is a RangeError, not a crash. Values are NaN-boxed in 64
bits. Each realm has a heap of its own, collected by mark and sweep at
safe points, and freed whole with the realm.

The language is ES5 with most of what came after: `let` and `const`,
arrows, classes (fields, private names, static blocks, getters, `super`),
destructuring, default, rest and spread, template literals, `for-of`,
iterators and generators, `async`/`await` and async generators, `?.`,
`??`, `**`, symbols, `Map`, `Set`, `WeakMap`, promises with microtasks,
`JSON`, `Date` with the time zone, `Math`, a backtracking regular
expression engine of its own (named groups, lookbehind, `u`, `y`, `s`),
and errors with stacks and line numbers. Numbers print as the shortest
string that reads back (Grisu2, with an exact fallback). A budget and an
interrupt hook stop a script that will not end.

`js file.js` runs a script, `js -e 'code'` some code, and `js` alone is a
REPL. `js -t` runs [`/usr/share/js-tests/`](rootfs/usr/share/js-tests/):
44 files, 2539 checks whose expected output came from Node, under virtual
time. 2536 pass, on the host and on nyrf (in under half a second); the three that fail
are one Grisu2 tie and two places where a regular expression without `u`
should see an astral character as two units. jQuery, React, lodash, d3,
three.js, Babel and the TypeScript compiler (3 MB) all parse.

### python: Python 3, interpreted on nyrf

[`userland/python/`](userland/python/) is a Python 3 of our own, about
27,000 lines of C: `python file.py args`, `python -c 'code'`, `python -m
module`, or the `>>>` prompt with no arguments. It is four stages:
- **Tokens.** INDENT and DEDENT from a stack of widths; strings come out
  with their escapes done, except f-strings, whose fields the parser cuts
  out and parses with a tokenizer of their own.
- **A parser** to a syntax tree, recursive descent from the grammar's
  loosest level to its tightest. Errors are SyntaxError and IndentationError
  with CPython's words: `expected ':'`, `unexpected indent`, `'(' was never
  closed`.
- **A compiler** finds every scope - module, function, lambda, class body,
  comprehension - and what each name is in it (local, cell, free, global),
  then writes 32-bit instructions for a stack machine, counting the stack's
  depth so each frame gets exactly the room it needs. A return, break or
  continue out of a `try`, a `with` or an `except` runs that block's exits
  where it happens.
- **The machine** runs a call from Python to Python in its own loop: the
  new frame is just the current one. Recursion goes as deep as
  `sys.setrecursionlimit` allows (150,000 is fine), and only calls through C
  - a `__repr__` that `print` calls, a sort's key - nest, each checked
  against the C stack: too deep is RecursionError, never a fault.

Small ints live inside the value, so counting allocates nothing; bigger
ones are arbitrary precision (Knuth's division, CPython's 4300-digit limit
on text). Strings are UTF-8, indexed by code point. A dict keeps insertion
order the compact way CPython does; a set probes as CPython's, so `{3, 1,
2}` prints `{1, 2, 3}` here too. Classes have the C3 order, `super()`,
properties, class and static methods, metaclasses, `__slots__` taken as
plain attributes, and every dunder; a subclass of list, dict, int or str
keeps the built-in value inside. There are generators with `send`, `throw`
and `yield from`, `with`, `match`, the walrus, f-strings with the whole
format mini-language, and `%`. A float prints as CPython prints it, the
shortest text that reads back, by exact decimal conversion
([`dtoa.c`](userland/lang/dtoa.c)); `math` and `**` use functions worked in
double-double and rounded once ([`dmath.c`](userland/lang/dmath.c)),
because the system's libm, good to a few units in the last place, would
print `2 ** 0.5` as 1.414213562373095.

An exception nothing caught prints its traceback as CPython does - `File
"/home/root/x.py", line 3, in main`, the line's text, `ZeroDivisionError:
division by zero` - which is what an editor reads to put the error on its
line. Out of memory is MemoryError: a large allocation that fails says so at
once, and a small one is met from a reserve while the next instruction
raises it.

The modules in C are `sys`, `os` and `os.path`, `time`, `math`, `random`,
`json`, `string`, `gc` and `nyrf` - the terminal: `nyrf.getkey(timeout)`,
`nyrf.termsize()`, `nyrf.sleep(ms)` and the keys' codes. The rest are
Python in [`/usr/lib/python`](rootfs/usr/lib/python/): collections
(Counter, defaultdict, deque, namedtuple, OrderedDict), itertools,
functools (`lru_cache`, `partial`, `wraps`), dataclasses, enum, abc, copy,
heapq, bisect, operator, typing, io (`StringIO`), traceback, warnings,
statistics, textwrap, fnmatch and glob. `import` finds `.py` files in the
script's folder and there.

[`/usr/share/py-tests`](rootfs/usr/share/py-tests/) has eleven test files
and what CPython 3.14 printed for each; `python /usr/share/py-tests/run.py`
runs them with their output captured and compares every line. **481 of 481
lines match, on Linux and in nyrf**, and they still match when the collector
runs every 16 KiB of allocation, which is how a collector's blind spots
show. [`/usr/src/py`](rootfs/usr/src/py/) has programs to try: a word
counter, a sieve, a JSON round trip, hangman on `nyrf.getkey`, and a
benchmark. In nyrf (WHPX):

| | Python |
| --- | --- |
| fib(25), recursive | 32 ms |
| a 1e6-step `for` loop | 24 ms |
| a 1e6-step `while` loop | 49 ms |
| a list of 100,000 by `append` | 9 ms |
| 20,000 string concatenations | 62 ms |
| a dict of 100,000 string keys | 103 ms |
| sorting 100,000 floats | 113 ms |
| 100,000 objects, a method each | 254 ms |
| the primes below a million | 46 ms |

Not there: complex numbers, `re`, threads, `async`, `datetime`, `__del__`
(nothing runs Python code when the collector frees), and the C extension
API.

### lua: Lua 5.4, interpreted on nyrf

[`userland/lua/`](userland/lua/) is a Lua 5.4 of our own: `lua file.lua
args`, `lua -e 'code'`, `lua -` or the `>` prompt, where a line is tried as
an expression first. A parser resolves every name to a local slot, an
upvalue or a field of `_ENV`, and the tree compiles to bytecode for a stack
machine whose Lua-to-Lua calls never grow the C stack; tail calls reuse
their frame. Integers and floats are separate subtypes, with `//` and the
bitwise operators; tables have an array part and a hash part; short strings
are interned in a weak table. Each coroutine runs on a C stack of its own,
so `coroutine.yield` works from inside `pcall`, metamethods, and even
`table.sort` and `gsub` callbacks. Errors and tracebacks read as the
reference's, `(global 'x')` included, and an uncaught one prints `lua:
path:line: message` and a `stack traceback:`. The string library has its
own pattern matcher; `math.random` steps xoshiro256** as 5.4 does.
Libraries: base, string, table, math, os, io, utf8, coroutine,
package/require, a basic debug, and `nyrf` (`getkey`, `termsize`, `sleep`).

[`/usr/share/lua-tests`](rootfs/usr/share/lua-tests/) holds thirteen files
with what Lua 5.4.8 printed: **507 of 507 lines match, on Linux and in
nyrf**. [`/usr/src/lua`](rootfs/usr/src/lua/) has a word counter, a sieve,
JSON and 2048. In nyrf fib(25) takes 18 ms, a 1e6-step loop 29 ms, a
100,000-element table 16 ms and 100,000 coroutine switches 21 ms. Filling
memory, a 1 GiB `string.rep` and a recursion of ten million each give an
error `pcall` catches. Not there: `__gc`, `__close` (a `<close>` is a
`<const>`), binary chunks and `string.pack`.

### The ground both stand on

Both interpreters are written over [`userland/lang/`](userland/lang/), and
over nothing of the system but the C library, so the same sources build into `/bin` and
into an ordinary Linux program, where their tests run in seconds beside
the real CPython and Lua. [`plat.c`](userland/lang/plat.c) is files,
output, time, keys and the terminal's size on nyrf's system calls or on
POSIX, plus a `setjmp` and the stack switch coroutines run on.
[`gc.c`](userland/lang/gc.c) is their heap: mark and sweep, objects up to
4 KiB in 64 KiB blocks of one cell size, larger ones on their own. Marking
starts from the interpreter's roots and from every word of the C stack and
registers that points into an object, so C code holds objects in local
variables across any allocation without registering them; cycles go like
everything else. A collection starts when what was allocated since the
last one reaches what survived it, and the mark stack, if the heap is too
full for it to grow, drops what it cannot hold and traces the marked
objects again. [`dtoa.c`](userland/lang/dtoa.c) and
[`dmath.c`](userland/lang/dmath.c) are the exact conversions and functions
above.

### Every CPU

With more than one CPU ([`kernel/arch/x86_64/smp.c`](kernel/arch/x86_64/smp.c)),
the kernel stays on CPU 0 and programs run on all the others. The kernel is
still the uniprocessor it was written as: every kernel task, every device
interrupt and every system call runs on CPU 0, so an interrupts-off section
still excludes everything that touches kernel data, and the timing `make
check` measures is unchanged. What the other CPUs add is room for programs. A
program busy on a worker takes nothing from the desktop, and two of them run
side by side at full speed (`primes 100000000`: 773 ms alone, 784 and 780 ms
together).

- **Starting them.** The MADT lists the CPUs. Each is started with INIT and
  two Startup IPIs at a page below 1 MiB, where a trampoline
  ([`ap_boot.asm`](kernel/arch/x86_64/ap_boot.asm)) takes it from real mode
  through protected mode into long mode on the kernel's page tables. There it
  is given CPU 0's control registers and PAT, the kernel's GDT and IDT, a TSS
  of its own, its Local APIC and a 10 ms tick. Each CPU's TSS is also how it
  knows which CPU it is: `str` reads the task register, a ring-3 program
  cannot change it, and it causes no exit to a hypervisor.
- **Handing programs over.** A process's task is *away* while its ring-3 code
  is on a worker or waiting for one. It moves through two queues under one
  spinlock: from CPU 0 to the workers at each return to ring 3, and back for
  each system call or fault. A system call taken on a worker resumes on
  CPU 0 through a frame built on the task's own stack, as if the interrupt
  had arrived there. A task changes hands only once the CPU giving it up has
  left its stack: the interrupt stub passes it on after the switch. The few
  calls that read only the program's own state or the clock (`getpid`,
  `uptime`, `time`) a worker answers itself, in 155 ns. One that needs
  CPU 0 makes the round trip in about 2 µs, because a CPU expecting work
  looks for it rather than halting and waiting for an IPI.
- **Time slices and Ctrl+C.** With more programs than workers, they take
  turns each worker tick. Ctrl+C sets the program's flag, and the worker that
  has it sends it to CPU 0 to end at its next tick. `kill` does the same for
  a task that is away.
- **`cpus`** shows each CPU and what it ran over a quarter of a second, and
  `fetch` counts them. `make run` gives the machine four CPUs; `make check`
  keeps one, so what it measures is CPU 0 alone.

What it does not have yet: `fork` (programs start others with `spawn`
instead), pipes that stream between programs running at once (a pipe's
stages run in turn), signals beyond Ctrl+C, and kernel code on more than
CPU 0.

A trap worth knowing about in the trampoline: loading a segment
descriptor makes the CPU set its accessed bit, a write to the GDT, and the
trampoline's page is read-only once paging is on. So the far jump into long
mode page-faulted with no IDT to take the fault, and the CPU triple-faulted.
QEMU's own CPU does not enforce this, but hardware under WHPX does, which is
why the descriptors are now written already marked accessed.

## The network

[`kernel/net/`](kernel/net/) is a network stack written from the Ethernet
frame up, with no code taken from anywhere.

- **The cards**, each polled, not interrupt-driven: the network task looks
  at the receive ring, which is plain memory, every tick while traffic
  flows and every 10 ticks otherwise.
  - Intel's e1000 family ([`e1000.c`](kernel/net/e1000.c)), the 82540EM
    that QEMU and VirtualBox emulate, and the 82574L: two rings of 64
    legacy descriptors.
  - Realtek's RTL8111/8168 ([`rtl8168.c`](kernel/net/rtl8168.c)), the
    Ethernet port of most laptops (see [real hardware](#real-hardware-a-laptop)).
  - USB network devices ([`usbnet.c`](kernel/dev/usbnet.c)): a phone
    tethering over RNDIS or CDC-NCM, a dongle over CDC-ECM.
  - Wi-Fi ([`kernel/net/wifi/`](kernel/net/wifi/)): a radio, once joined
    to a network, is one more card, named `wifi` (see [Wi-Fi](#wi-fi)).

  A driver hands its card to the stack with `net_attach()`, and a USB one
  takes it back with `net_detach()` when it is pulled out. The stack uses
  the first card, in the order they came, that has a link - a cable or a
  phone before Wi-Fi, which is used only when neither has one - and moves
  to another when that one loses its link; a new card or a link that comes
  back means asking DHCP again, since it may be another network. `netinfo`
  lists the cards, which is in use and their links.
- **The stack** ([`net.c`](kernel/net/net.c)): Ethernet, ARP with a cache,
  IPv4, ICMP (it answers pings and sends them), UDP sockets, a DHCP client
  that renews its lease, a DNS resolver with a cache, and SNTP.
- **TCP** ([`tcp.c`](kernel/net/tcp.c)): connections out and in, with a
  64 KiB buffer each way. Retransmission is go-back-N with a doubling
  timeout. Flow control comes from the window, a closed window is probed,
  and the peer's MSS is read from its SYN. A listener queues eight finished
  handshakes for `tcp_accept`; its SYN-ACK is retried on the same timer.
- **HTTP/1.1** ([`http.c`](kernel/net/http.c)): GET and POST, chunked and
  gzip bodies (through `zlib.c`), up to eight redirects, and URL resolution
  for links.
- **TLS 1.3** ([`tls.c`](kernel/net/tls.c)): the client side of RFC 8446,
  with X25519 and TLS_AES_128_GCM_SHA256 or TLS_CHACHA20_POLY1305_SHA256.
  The cryptography is our own ([`kernel/lib/crypto.c`](kernel/lib/crypto.c)):
  SHA-256/384/512, HMAC, HKDF, X25519, ChaCha20-Poly1305 and AES-128-GCM
  (and, for Wi-Fi, SHA-1 and AES a block at a time, both ways).
  It was checked against the test vectors in RFC 5869, RFC 7748 and
  RFC 8439 and in the GCM specification, and against Python's hashlib.
  Wikipedia, GitHub and DuckDuckGo all load over it.
- **TLS 1.2**, for the servers with nothing newer (xkcd.com, for one): the
  same file, RFC 5246. It uses ECDHE over X25519 or, for servers that insist,
  P-256, with an RSA or ECDSA certificate and AES-128-GCM or
  ChaCha20-Poly1305 (RFC 5289 and 7905). It uses the extended master secret
  (RFC 7627) when the server has it. A 1.3 server that answers 1.2 has its
  downgrade sentinel checked, so a hello cut down on the way is refused.
  The ServerKeyExchange's signature over both randoms and the key is checked
  like CertificateVerify, PKCS#1 v1.5 included, since 1.2 allows it. P-256
  Diffie-Hellman is a double-and-add over the ECDSA code's point
  arithmetic. It was checked against a local Python server held to 1.2 and
  P-256, with an RSA and an ECDSA certificate, and live against xkcd.com
  and badssl.com's 1.2-only hosts.
- **Certificates** ([`x509.c`](kernel/net/x509.c), on
  [`kernel/lib/pubkey.c`](kernel/lib/pubkey.c)): the server's chain is
  checked the way browsers check it. Each certificate must be signed by the
  next, and the last by one of Mozilla's 146 roots
  ([`rootfs/etc/ssl/certs.pem`](rootfs/etc/ssl/)). The first must name the
  host in its subjectAltName (a wildcard covers one label), every one must
  be within its dates, and the server's CertificateVerify must be signed
  with the first one's key. The signature code covers RSA (PKCS#1 v1.5 and
  PSS, up to 4096 bits) and ECDSA on P-256 and P-384, over a Montgomery
  bignum. On the host it reads all 146 roots and checks 118 self-signatures
  with none bad; the other 28 use SHA-1, which is never needed. Live, it
  verifies both ECDSA servers (example.com, Let's Encrypt) and RSA-PSS
  servers (kernel.org, debian.org, bbc.com).

From the shell: `ip` shows the address, `ping`, `host` and `ntp [set]` work
as you'd expect, `netstat` lists TCP connections, and `curl [-i] [-o file]
url` fetches a page. While a network command waits for an answer it lets go
of the shell lock, so the other terminals carry on. `make run` gives the
machine QEMU's user-mode network (`-nic user,model=e1000`); `make check`
keeps `-net none`, so the network is never part of what the check measures.

**A terminal on another computer.** `ssh [-p port] [user@]host` is an SSH 2
client of our own ([`ssh.c`](kernel/net/ssh.c)). Keys are agreed with
curve25519-sha256. The server proves who it is by signing the exchange
with its host key, checked as ecdsa-sha2-nistp256 or rsa-sha2-256 on the
public-key code the certificates use. From then on, packets are aes128-ctr
with hmac-sha2-256 both ways. The host key is compared with
`~/.ssh/known_hosts`, written in OpenSSH's own format. The first time, its
SHA-256 fingerprint is shown and kept only if you say yes. After that, a
different key ends the connection with a warning. Logging in is by
password or keyboard-interactive, typed without being shown. The session is
a pty the size of the terminal, told when that changes, with keys sent as
an xterm sends them and the output drawn by the terminal emulator. Enter,
`~`, `.` disconnects from this side, as in OpenSSH, and a server that wants
fresh keys midway gets them. Tested against test.rebex.net, its ECDSA and
RSA host keys both, logging in, running commands, `exit`, a second
connection to the now-known host, and the escape. Public-key logins wait
for a key of nyrf's own to sign with. ssh-ed25519 host keys are not
checked, but servers offer the other two as well.

**Sharing files with another computer.** `serve [folder] [port]` shares a
folder (`~` by default) over HTTP on port 8080
([`httpd.c`](kernel/net/httpd.c)), and `make run` forwards that port from
the host. So http://localhost:8080 in the host's own browser shows the
folder as a page, light or dark as the browser prefers, with folders
first and each file's size and date. A click downloads a file. Dropping
files anywhere on the page, or choosing them, uploads them into the
folder shown. `curl -T file http://localhost:8080/name` puts one from the
command line. Paths cannot leave the folder: a `..` anywhere is refused,
even percent-encoded, and an uploaded file keeps only the last part of its
name. There is no password. Under QEMU only the host can reach it, but on a
real network anyone who can reach the address could read and add files,
so it runs only until `serve stop`. Tested from the host: listings, a
76.8 KB binary upload that comes back byte for byte, `PUT`, and both
escapes refused with 403.

**Claude.** [`claude.c`](kernel/net/claude.c) asks Claude through
Anthropic's Messages API: one POST with `"stream": true`, and the answer's
server-sent events read as they arrive over TLS, the text handed on piece
by piece. The reply's content blocks are rebuilt as JSON as they come - a
thinking block and its signature included - because the next turn of a
conversation has to send them back unchanged. Opus and Sonnet 5.5 are
asked with the API's server-side fallback, so a request one model declines
on safety grounds is answered by another; an account without that beta is
told so in a 400, and the request is made again without it. A busy or
overloaded API (429, 529, 5xx) is tried again a little later. It signs in
with an API key from console.anthropic.com, kept in `~/.config/claude`: a
claude.ai subscription has no way in for a program of our own. In the
shell, `claude <question>` streams an answer into the terminal, and
`claude key`, `model`, `effort` and `base` set what the apps share.
`tools/mock_claude.py` stands in for the API in tests, the real one's
events, chunking, errors and signatures included; against
api.anthropic.com itself, a made-up key gets TLS 1.3, a verified chain and
a clean `invalid x-api-key`.

Underneath, `http_send()` takes any method, the caller's headers and a body
of any type, and can hand a 2xx answer's body over as it arrives, chunked
coding undone a byte at a time; the answer's headers stay readable, a
`Set-Cookie` at a time.

## Wi-Fi

nyrf joins Wi-Fi networks - open ones and WPA2-Personal - with an 802.11
station of its own, written here from the standard. It is in two halves
that meet at [`include/kernel/wifi.h`](include/kernel/wifi.h). A radio's
driver knows its chip: how to wake it, tune a channel, and move raw
802.11 frames in and out; the laptop's Realtek RTL8852BE has its own
(kernel/dev/rtw89/). The station, in [`kernel/net/wifi/`](kernel/net/wifi/),
knows 802.11 and nothing of any chip - so it was made right against a
simulated radio and simulated access points, in QEMU, before the chip's
driver ever ran.

**What it does** ([`station.c`](kernel/net/wifi/station.c), one task):

- **Scans** 2.4 GHz channels 1-13 and the 5 GHz ones without radar rules
  (36-48, 149-165). On 1-11 it sends a probe request and listens 60 ms;
  elsewhere it only listens, 110 ms, for a beacon, as a radio that does
  not know which country it is in must. Beacons and probe responses are
  read for the name, the rates, the channel, the signal and the RSN
  element ([`frames.c`](kernel/net/wifi/frames.c)), into a table kept
  strongest first; a network that was not heard on the last round is
  gone.
- **Knows what it cannot join, and says so:** WPA3 (SAE),
  WPA2-Enterprise, TKIP or a TKIP group key, WEP, the first WPA,
  networks that require protected management frames or admit only
  802.11n stations. They are listed, marked, and refused with the reason.
- **Joins**: Open System authentication, association with the access
  point's rates and, for WPA2, an RSN element asking for PSK and CCMP
  for both keys; each step tried three times. It joins as an 802.11a/g
  station - no HT elements - so the access point sends it legacy rates,
  54 Mb/s at most, and plain data frames; block-ack offers are declined.
- **WPA2-Personal** ([`eapol.c`](kernel/net/wifi/eapol.c),
  [`wpa_crypto.c`](kernel/net/wifi/wpa_crypto.c)): the passphrase becomes
  the PSK by PBKDF2-HMAC-SHA1 (4096 rounds, the SSID as salt), and the
  four-way handshake makes the PTK with 802.11's PRF, checks every MIC
  and replay counter, unwraps the group key with AES key wrap, and
  refuses a message 3 whose RSN element is not the beacon's (a
  downgrade). Group rekeys are answered. A WPA2 network that goes quiet
  after our message 2, or sends us away then, did not take the password,
  and that is what it says: "the password was not accepted".
- **CCMP in software**, both ways: AES-128 in CCM mode over each frame,
  its AAD and nonce from the header, a 48-bit packet number, and receive
  numbers kept per key and per traffic class, so a replayed frame is
  dropped, as is one with a wrong MIC or one in the clear. The driver
  never sees a key.
- **The data path** ([`data.c`](kernel/net/wifi/data.c)): data frames to
  Ethernet frames and back through LLC/SNAP, EAPOL kept for the
  supplicant, our own broadcasts that the access point relays back
  dropped. It is a `nic_t` named `wifi`, so DHCP, DNS, TCP, TLS and the
  browser use it as they use a cable - which, when there is one, wins.
- **Stays joined.** The access point must be heard from: after 2 s of
  nothing it is probed, after 3.5 s it is lost. Lost, or deauthenticated,
  the station tries the same access point at once, then scans for the
  network with a growing pause until it is back - unless you left it or
  turned Wi-Fi off. There is no power saving: the radio always listens.
- **Remembers networks** in `~/.config/wifi`, the latest joined first,
  with the PSK rather than the passphrase, and joins the strongest of
  them by itself - at boot, and every half minute while none is joined.
  `wifi off` is remembered too.

**Joining one.** In the top bar, the Wi-Fi icon - its arcs lit as strong
as the signal, hollow when not joined, struck through when off - opens a
menu: a switch, the networks with their signal and a padlock for those
with a password, a tick on the one joined, then *Other Network…* for one
that does not announce its name, and *Wi-Fi Settings…*. Choosing a
network with a password opens a dialog for it (show or hide it, Join or
Cancel), which stays until the station has joined or says why not.
Settings has a Wi-Fi page: the switch, the networks, the remembered ones
with Forget. In the shell:

```
wifi                          the radio, the state, the address
wifi scan                     the networks near, strongest first
wifi join nyrf-home 'correct horse battery'
wifi join cafe                an open one, or a remembered one
wifi leave | on | off | known | forget name
```

**How it was tested, without a radio.** QEMU has no Wi-Fi device, so
[`hwsim.c`](kernel/net/wifi/hwsim.c) is a radio whose air is a program
on the host: QEMU's RTL8139 is given a TCP socket for its network
(`-netdev stream`), and every 802.11 frame - and the radio's own tune,
BSSID and power messages - goes over it in an Ethernet frame of type
0x88B5. It takes the card only when it is QEMU's and the simulator
answers, so a real RTL8139 is left alone.
[`tools/wifi_ap_sim.py`](tools/wifi_ap_sim.py) plays four access points
on that air - nyrf-home (WPA2, 5 GHz), nyrf-open, nyrf-wpa3 (SAE only)
and a weak Cafe Lumen - heard only while the radio is tuned to their
channel: beacons, probe responses, authentication, association, the
authenticator's side of the four-way handshake (message 1 three times,
then reason 15, as hostapd does), CCMP with replay checks, and a group
rekey when asked. Behind them is a LAN: ARP, ping, DHCP, DNS and HTTP
over a small TCP of its own; `--wifi-internet` carries other connections
and names on to the host's network, as a NAT would. Its cryptography is
written a second time, independently - AES in pure Python, PBKDF2 and
HMAC from hashlib - so the two sides agreeing is itself a test.
`python tools/drive.py --wifi-sim "cmd:wifi scan"` starts one beside a
session, with steps `sim:deauth`, `sim:rekey`, `sim:quiet:SECONDS` and
`sim:arp`.

**`make check-wifi`** proves it in two parts:

- **The cryptography**, against the test vectors its standards publish:
  FIPS 180-4 and RFC 2202 for SHA-1 and HMAC-SHA1, FIPS 197 both ways
  for AES, 802.11 Annex J's PSKs ("password" on "IEEE" is f42c6fc5…),
  PRF-512 cases and CCMP frame, RFC 3394 for the key wrap and RFC 3610's
  first packet for CCM - and a CCMP frame with one bit flipped refused.
  All 18 hold on the host ([`tools/test/wifi_crypto_test.c`](tools/test/wifi_crypto_test.c))
  and again in the kernel when a radio first attaches.
- **The station, end to end** ([`tools/wifitest.py`](tools/wifitest.py)):
  three boots under the host's hypervisor, 35 checks judged from the
  shell, the kernel's log and what the access points saw - a scan of all
  four networks with their security, channel and band; WPA3 refused with
  its reason; a wrong passphrase refused as such, after the access point
  saw a bad MIC and gave up; the right one joined with DHCP, ping, DNS
  and a 19 KiB page over TCP; a scan while joined, the network still
  there after; the PSK and not the passphrase on disk; a group rekey,
  then a broadcast ARP under the new key answered; a deauthentication
  and six seconds of silence, each rejoined by itself; leave, an open
  network, off and on; a reboot that rejoins by itself; and a cable
  preferred to the radio. **35 of 35 pass**, in 45 s. With `--internet`
  one more: TLS 1.3 to example.com, verified, through the simulated
  access point - and by hand, Wikipedia's 948 KiB Wi-Fi article.

**For the real radio**, the driver must: call `wifi_attach()` once its
chip can tune and send; hand every frame received to `wifi_rx()` -
beacons and probe responses from every network while scanning, so no
BSSID filter until `set_bssid()` names one, and broadcast and unicast to
our address after - as it was on the air, without the FCS, still
encrypted, with the signal in dBm and the channel it came in on;
acknowledge unicast frames to our address in hardware; retune in
`set_channel()` before it returns; and send what `tx()` is given as it
is, with no keys of its own and nothing encrypted or rewritten but the
sequence number and duration. Management frames go at a basic rate.

**Not yet:** WPA3 (SAE) and protected management frames; Enterprise;
TKIP and WEP; 802.11n/ac rates (it joins as a/g); power saving; moving
between access points of one network while joined (it moves only when
it loses the one it is on); hidden networks on the channels it only
listens on; DFS channels; and more than one radio.

## Real hardware: a laptop

The machine this is meant to run on next is an HP 240 G9: Alder Lake-P, a
Realtek RTL8111H Ethernet port, an ELAN touchpad on I2C, Intel Smart
Sound with a Realtek ALC236, an NVMe SSD, a PS/2 keyboard. QEMU emulates
none of the first three, so each driver for them logs every step with
what it read, and the log of every boot is kept on disk to bring back.

**The boot log** ([`bootlog.c`](kernel/dev/bootlog.c)). Every byte the
kernel sends to COM1 is also kept from its first line, with the
terminal's colours and cursor movements taken out, so it reads as plain
text. A line drawn again after a carriage return - the C prompt redraws
its line at every key - is kept as it was last drawn, and only finished
lines go into the file, so `c> int x = 5;` reads as on the screen, not
`c> c> ic> inc>...`. Once the home directory is mounted, a task writes it to
`~/.log/boot-N.log`, one more than the last, keeping the five newest; it
appends what is new every two seconds at first and every five after, and
before a reboot. The shell's session is mirrored to COM1 too, so running
`hwinfo` before rebooting into Windows puts its answer in the file. `dmesg`
shows the kernel's lines, `dmesg -a` all of it.

**Looking at the machine.** `lspci [-v]` lists every PCI function - found
by following the bridges from bus 0, so a device behind a root port is
seen whatever bus it is on - with its class, name and the driver that
took it. `hwinfo` gives the CPU, memory, display, disks, network cards
and links, USB devices, I2C controllers and touchpad, the sound codec,
and the PCI devices with no driver. `wifihw` is the Wi-Fi chip's
driver's own account (below). `netinfo` and `usbnet` show the network side.

**The IOMMU** ([`iommu.c`](kernel/dev/iommu.c)). Every driver gives devices
physical addresses, so if the firmware left Intel VT-d's translation or
its protected memory regions on, they are turned off at boot, as Linux
does when it does not use the IOMMU. Tested with QEMU's intel-iommu, with
translation turned on first.

**Ethernet: the RTL8168** ([`rtl8168.c`](kernel/net/rtl8168.c)), written from
what Linux's r8169 and FreeBSD's re(4) do. The chip's version is read
from TxConfig (XID 0x541 is the 8168H); from the 8168G on, the receiver
is gated while the FIFOs drain and the chip is taken back from its
out-of-band firmware; the MAC address comes from ERI 0xE0; then a reset,
two rings of 256 descriptors, the registers Linux's `rtl_hw_start` sets
(ASPM and clock requests off, the 8168G/H FIFO sizes, the receiver
ungated) and the PHY through its OCP window, reset and negotiating. It
is brought up by a task after boot, with a bound on every wait.
[`tools/test/rtl8168_sim.c`](tools/test/rtl8168_sim.c) compiles the driver
on the host against a simulated chip and checks the bring-up, the
registers it leaves, the link, a thousand frames each way across the
rings' ends, full rings and damaged frames; on the chip itself it is
untested.

**Wi-Fi: the RTL8852BE** ([`kernel/dev/rtw89/`](kernel/dev/rtw89/)), the
radio under the station ([Wi-Fi](#wi-fi)): a port of Linux's rtw89 driver
at v6.12, the 8852B's PCI Express paths, Realtek's code kept as they
wrote it wherever it touches the chip - the power sequences, the efuse,
the MAC's set-up, the firmware's download, the baseband and radio tables
(made from Linux's by [`tools/rtw89gen.py`](tools/rtw89gen.py)), the
transmit power with the world-wide limits, and the calibrations (RCK,
DACK, RX DCK, IQK, DPK, TSSI). Of its 603 ported functions, 525 are
Linux's but for whitespace ([`tools/rtw89diff.py`](tools/rtw89diff.py)
compares them); the other 78 differ where mac80211's state
is replaced by the driver's own, other chips' branches are gone, or a
function is shared between files. The
firmware is linux-firmware's `rtw89/rtw8852b_fw-1.bin` (0.29.29.15),
in the initrd at `/lib/firmware/rtw89/`. Bring-up follows Linux's
order - the probe, then what mac80211 does when the interface comes up -
in a task of its own; one task then polls the rings, no interrupts. It
leaves out power saving, block acknowledgement, hardware keys (the
station encrypts), 40 MHz and wider, and the dynamic gain, frequency
offset and rate tracking other than the thermal one; ASPM and clock
requests are off on its link.

Its boot log reads step by step: the PCI function, the registers'
first read, the chip's cut, `power on: done`, `firmware 0.29.29.15
downloaded and running in N ms` (twice: once to read the efuse, once to
start), the efuse's MAC and RFE type, the MAC initialised, the tables
written, each calibration with its time and result; then two seconds
each on channels 1, 6 and 11 (with one probe request each) and 36: the
frames, beacons, networks and strongest signal heard, the probe
responses to it (whose retransmissions say whether the chip acknowledged
them), and the first frames' release reports; `ready: attached`. A step
that fails says `bring-up stopped at <step>: <why>`, and the chip is left
with its DMA, power and bus mastering off. `wifihw` shows the same and
the counters since. [`tools/test/rtw89_test.c`](tools/test/rtw89_test.c)
runs the driver's files on the host against a simulated chip: the
firmware file and 3000 damaged copies, the tables, the descriptors
against Linux's bit positions, the rings across their ends, full rings,
every kind of received packet, and the polled error status - 30034
checks. On the chip itself it
is untested.

**USB storage** ([`usbstore.c`](kernel/dev/usbstore.c)): sticks and USB
drives, as disks like the SSD - their partitions read, nyrf's FAT32 on them
mounted, every write still only inside nyrf's own partitions. Bulk-Only
Transport with SCSI commands, which almost every stick speaks: a 31-byte
wrapper, the data in one transfer of up to 64 KiB (sixteen pages physically
one run, from `pmm_alloc_run()`), and the 13-byte status asked for once the
data is in - asked for before, QEMU's stick never sends it when the data
exactly filled its last packet, and Linux goes step by step too. A command
the device fails is asked about (REQUEST SENSE) and tried again; a device
that stops answering is given up on, and its disk fails as an unplugged one
does. **nyrf runs from a stick:** `nyrf-usb.img` is laid out as an install
is, and when the loader booted a system partition no disk has yet, the
kernel starts the USB controller early and waits, up to eight seconds, for
the stick to show itself, then mounts its nyrf-system and nyrf-home -
the home, `update` and the rollback all on the stick. Tested in QEMU with
`tools/drive.py --usb=IMG` beside a disk laid out as the laptop's, with its
own nyrf partitions: the stick's were used, a file outlived a reboot, an
update went into the stick's slot b, came up and was kept, and the laptop
disk hashed the same, partition for partition, before and after.

**USB networking** ([`usbnet.c`](kernel/dev/usbnet.c)), the way to a network
that can be tested today. The xHCI driver offers every device that is
not a keyboard or a pointer to class drivers, each of its configurations
in turn (a dongle's CDC one usually comes after its maker's own), with
bulk and interrupt endpoints and recovery from a halted one. This one
speaks:
- **CDC-ECM**, one frame per transfer: USB Ethernet dongles (the RTL8153
  ones among them) and QEMU's usb-net;
- **CDC-NCM**, frames gathered into blocks: newer Android phones;
- **RNDIS**, each frame behind a header, set up with control messages:
  Android's classic USB tethering.

Where a device offers several, ECM is taken, then NCM, then RNDIS;
`usbnet prefer rndis` changes that for the next one plugged in. Tested in
QEMU with `-device usb-net` on qemu-xhci and no other card: as ECM and,
after `usbnet prefer rndis` and the device unplugged and plugged again,
as RNDIS - DHCP, ping, HTTPS, and Wikipedia's 968 KiB USB article.
NCM has no device in QEMU. The xHCI driver takes the chipset's
controller, at 00:14.0, when a machine has a second one for Thunderbolt.

**The touchpad** ([`i2c_dw.c`](kernel/dev/i2c_dw.c), [`i2c_hid.c`](kernel/dev/i2c_hid.c),
[`hid.c`](kernel/dev/hid.c), [`touchpad.c`](kernel/dev/touchpad.c)). It is on
I2C: a DesignWare I2C master behind the chipset's LPSS, polled, and on it
a device speaking HID over I2C. With no AML interpreter, ACPI's tables
are searched by their bytes for each Device's I2cSerialBus resource and
what its `_INI` stores into it (HP's firmware picks the touchpad's maker
at run time); this laptop's own tables, read from Windows' registry, give
"ELAN0794 at 0x15 on \_SB.PC00.I2C1, 400 kHz, HID descriptor at 0001" -
where Windows has it. Those are tried first, then the usual addresses,
never one ACPI gives to another kind of device (this machine has power
monitors at 0x15 on another bus). The device is reset, its report
descriptor parsed - and logged in full, once, with where each field of
the touch pad's report lies - and a precision touchpad switched to
reporting contacts. Its interrupt line is a GPIO pin of a controller not
driven here, so it is read 125 times a second instead, and read again at
once after each report; how it answers that is logged, and the first few
clicks.

This ELAN (04f3:30a0) is a *hybrid* pad: each report names one finger,
the first of a scan carrying the count of them all and the rest a count
of 0. Taken one at a time, each report said the other fingers had gone,
so nothing with two fingers worked. Reports are now put together into
frames first, and from frames come, as on a Mac
([`touchpad.c`](kernel/dev/touchpad.c), worked in millimetres from the
descriptor's physical units):

- **the pointer**, about 4 pixels a millimetre when the finger is slow,
  rising to 17 at 150 mm/s and 30 at 400 - a Mac's curve, roughly - so
  aiming is fine and a flick crosses the screen;
- **tap to click**: a tap (under 220 ms, moving under 1.8 mm) is a left
  click, two fingers a right click, three a middle one; a tap and then a
  touch that moves drags, and two taps are a double click;
- **the pad pressed** (a clickpad: one button under all of it): a left
  click, or a right one with two fingers on it or a finger in its
  bottom-right corner; the pointer holds still while the pressing finger
  rolls, and a thumb resting at the bottom while another finger works is
  not counted;
- **two-finger scrolling**, up and down or across - the first millimetre
  picks the axis - a notch each 3 mm slowly and each 1.1 mm quickly,
  naturally (the page follows the fingers), and carried on after a flick,
  slowing to a stop, until a finger touches again; sideways reaches a
  window as `GUI_HWHEEL` (Code scrolls with it);
- **palms**: a contact the pad is not confident of is no finger, and
  makes a touch no tap.

`~/.config/desktop` keeps `tap=1`, `natural=1` and `tpspeed=5` (1 to 10);
Settings, System, has the first two. Until its input mode is accepted the
pad reports as a mouse, and those reports are still used.
[`tools/test/touchpad_test.c`](tools/test/touchpad_test.c) feeds every
gesture, as report sequences, to two pads - one laid out as this ELAN is,
one Microsoft's sample with two fingers a report - and checks what comes
out (59 checks); [`tools/test/hid_test.c`](tools/test/hid_test.c) checks
the parser, and [`tools/test/acpi_i2c_test.c`](tools/test/acpi_i2c_test.c)
runs the ACPI search over table files.

**The keys.** HP puts mute and the volume on F6 to F8, sending the PS/2
scancodes E0 20, E0 2E and E0 30; the decoder now knows those and the
other media keys (E0 22 play or pause, E0 24 stop, E0 10 and E0 19 the
previous and next track), and logs, once each, any other 0xE0 code -
`[kbd]   unhandled e0 xx` - so the boot log says what this keyboard's
other keys send. A USB keyboard's media keys, on a HID interface of their
own in the consumer page, are read through its report descriptor. The
volume keys step a sixteenth (Shift+Alt, a sixty-fourth) and mute keeps
the level; muted, the codec's converters are muted too. Play, stop, next
and previous go to Music, or to Spotify. The brightness keys of this
laptop go to its firmware, through ACPI events nyrf cannot hear (it runs
no AML); [`backlight.c`](kernel/dev/backlight.c) reads the display
engine's backlight PWM and logs it, and where the firmware left it on,
Super+F1 and Super+F2 and a slider in Settings, Display, set its duty -
never below a twentieth.

**Sound.** The Smart Sound controller calls itself a multimedia device
(class 0x0401), not HD Audio, so [`sound.c`](kernel/dev/sound.c) now takes
the Smart Sound controllers by their IDs and does what Linux does for
them as HD Audio: snooping on, clock gating off while the link resets,
the link powered at a clock other than 6 MHz. A codec with speakers and
a headphone jack has both driven, and the speakers go quiet while
headphones are in.

**On the laptop**, after booting nyrf: plug in an Ethernet cable, or
connect a phone by USB and turn on USB tethering (Android: Settings,
Network, Hotspot and tethering, USB tethering), and check with `netinfo`;
run `hwinfo`; then reboot into Windows and send `~/.log/boot-N.log` from
the home partition.

## The web

**Web** ([`kernel/gui/app_web.c`](kernel/gui/app_web.c)) is a browser on an
engine written for it ([`kernel/web/`](kernel/web/)), with no outside code:

- **HTML** ([`html.c`](kernel/web/html.c)): a tokenizer and the
  tree-building rules real pages depend on. That covers implied end tags,
  void elements, the raw text of script and style, character references by
  name and number (Windows-1252 included), and Latin-1 pages. An inline
  `<svg>` is kept as its markup, to be drawn as a picture.
- **CSS** ([`css.c`](kernel/web/css.c)): the page's `<style>` and linked
  stylesheets (fetched in document order, up to 40), `style=""`, and the
  old presentational attributes. Selectors cover tags, classes, ids,
  attributes, the four combinators, `:not()`, `:first-child` and its kin,
  `:nth-child()`, `:nth-of-type()`, `:only-child` and `:empty`. The cascade
  follows specificity, order and `!important`, with `inherit`, `initial`,
  `unset` and `all`. Custom properties work through `var()`, lengths through
  `calc()`, `min()`, `max()` and `clamp()`, and `@media` understands ranges
  (`width >= 1012px`) as well as `min-width`. Its blocks are kept with their
  queries, so a window made wider or narrower is styled again when it
  crosses one of the page's widths. `::before` and `::after` with words in
  their `content` become elements of their own. `linear-gradient()` is
  drawn top to bottom, and `text-transform` is applied. A rule that needs
  `:hover` never matches, and a "visually hidden" box is not drawn.
- **Layout** ([`layout.c`](kernel/web/layout.c)): block boxes with
  collapsing margins, lines of words on a shared baseline, and text-align.
  Floats sit at the side with the text around them, and `clear` is
  followed. Absolutely positioned and fixed boxes leave the flow and are
  placed against their containing block, and relative ones move. There are
  inline blocks, lists with every marker kind, `<details>` that open and
  close, and tables with `colspan`, `rowspan` and `vertical-align`, each
  column between its narrowest and widest. `max-height` with `overflow`
  clips. Images are scaled to their column, form fields and buttons are
  laid out as boxes, and a round border is drawn round. Text is Inter;
  `<pre>` and `<code>` use the terminal's bitmap font.
- **Flexbox and grid**: rows and columns, wrapping, flex-grow, flex-shrink
  (never under an item's narrowest) and flex-basis, gaps, every
  justify-content, align-items with stretch, auto margins that push an item
  to the far side, and inline-flex. A grid's columns are its tracks as
  written (px, %, fr, auto, `minmax()`, `repeat()`, `auto-fill`), and items
  go to their `grid-template-areas` area, their `grid-column` and
  `grid-row` lines, or the next free cell.
- **Pictures** ([`kernel/gfx/image.c`](kernel/gfx/image.c) picks by the
  bytes, not the name): PNG; JPEG, baseline and progressive
  ([`jpeg.c`](kernel/gfx/jpeg.c)); GIF's first frame ([`gif.c`](kernel/gfx/gif.c));
  WebP lossless and lossy with alpha ([`webp.c`](kernel/gfx/webp.c), which
  Wikipedia serves its thumbnails as); SVG with paths, arcs, shapes,
  strokes, transforms, `<use>`, `<style>` and `currentColor`
  ([`svg.c`](kernel/gfx/svg.c)), drawn again at the size it is shown; and
  ICO. `<picture>`, `srcset` and the `data-src` of lazy pages are followed.
  The WebP decoder was checked against Google's gallery and Wikimedia's
  thumbnails on the host, and a 3840x2400 progressive JPEG decodes in 241 ms.

A page is fetched, parsed, styled and laid out by a task of its own, and
handed to the window whole. That same task then fetches the page's pictures,
three at a time, and the window lays the page out again as they arrive.
Layout remembers, within one pass, what it has measured, and styling skips
rules whose ancestors are not there, so a resize of Wikipedia or GitHub
takes well under a tenth of a second.

**Fetching** ([`kernel/web/fetch.c`](kernel/web/fetch.c)) is shared by
every request a page makes. It follows up to ten redirects, sending cookies
and storing those set at each hop, and turns a POST into a GET where HTTP
says to. It sends a `Referer` (all of it to the same site, the origin to
another, none from https to http), keeps a 24 MB cache of pictures and
stylesheets that respects `no-store`, and reads `file:` and `data:` URLs.

**Cookies** ([`kernel/web/cookie.c`](kernel/web/cookie.c)) follow RFC 6265:
domain and path matching (with the common public suffixes refused),
`Max-Age` and `Expires`, `Secure` only over https, `HttpOnly`, `SameSite`
(Lax unless said, None only when Secure), and the `__Secure-` and
`__Host-` prefixes. Those that outlast the session are kept in
`~/.config/web/cookies`. `about:cookies` lists them by site, to forget one
site or all. A login form posting to a server that answers with a cookie
and a redirect stays logged in, as it does elsewhere.

**Forms** submit every kind of control: text, password, email, number,
search, hidden, checkboxes, radios, `<select>` (a list drops down, and the
keyboard moves through it), `<textarea>` and `<button>`. They go as GET or
POST, urlencoded, multipart or plain, with the pressed button's name and
value, its `formaction` and `formmethod`, `form=` for a control outside its
form, `required` checked, and disabled controls left out. Enter submits,
Tab moves between fields, and a field has a caret, a selection, words
(Ctrl+arrows), Ctrl+A, Ctrl+C, Ctrl+X and Ctrl+V.

**Text** is selected by dragging, a word by double-clicking, all by Ctrl+A,
and copied with Ctrl+C. A right click opens a menu for what is under the
pointer: a link (open in a new tab, copy its address, download it), a
picture (open it, copy its address, save it), the selection (copy, search
for it), or the page (back, forward, reload, Reader View, View Page Source,
Save Page).

The address bar suggests from history and bookmarks as it is typed into,
and searches when what is typed is not an address. Back and forward return
to where the page was scrolled. Reload, stop, home, Ctrl+L, Alt+arrows, F5
and Escape work, and a bar under the address shows a page loading.
`about:history` lists where it has been (kept in `~/.config/web/history`,
searchable, clearable). Ctrl+plus, Ctrl+minus and Ctrl+0 zoom, and the zoom
is remembered for each site. A file that is not a page downloads into
`~/Downloads` as it arrives, with its progress in the toolbar and in
`about:downloads`. `view-source:` shows a page's HTML, coloured, and Reader
View shows only its article. A failed load says why on a page of its own
(no such host, refused, timed out). A certificate that does not check out
stops the page with a warning and a way through for that host. `file:`
URLs show files, and folders as lists.

The lock is green when TLS (1.3, or 1.2) and the certificate both check out.
It is orange when the certificate does not, with a line saying why, and
absent for plain HTTP.

Up to twelve pages open as tabs, each with its own history and its own load,
which goes on whether the tab is in front or behind. Ctrl+T opens one, Ctrl+W
closes one, Ctrl+Shift+T opens the last closed again, Ctrl+Tab moves between
them, and a link clicked with Ctrl or the middle button opens in a new tab
behind. Ctrl+F finds in the page: every match is marked, "3 of 12" shows,
Enter, Shift+Enter or F3 moves on, and the one picked is scrolled to. The
star in the address bar, or Ctrl+D, keeps the page in `~/.config/bookmarks`,
and the start page shows what is kept.

It depends on no one's service. The start page is its own, and searches go
to DuckDuckGo's plain-HTML edition, which needs no script and keeps no
history. Wikipedia (narrow, or with its contents in a column when the
window is wide), Hacker News, GitHub's repository pages, DuckDuckGo,
Lobsters, CNN's text edition, text-only news sites and documentation read
well.

### Scripts

Pages' scripts run on nyrf's own JavaScript engine (below, under
Programs), inside the kernel, on a task of the page's own. The pieces:

- **The task** ([`kernel/web/script.c`](kernel/web/script.c)): a page with
  a script (or an `on...` attribute) gets "web-js", at the shell's
  priority, with a 512 KiB stack and x87/SSE registers of its own. It runs
  the page's scripts while the page loads, after its styles and before its
  first layout, so the first thing drawn is what the scripts made. Then it
  lives on as the page's event loop, asleep until there is input, a timer,
  an answer to a request, or the page is let go.
- **The lock.** The desktop and the script task share the page. The
  desktop holds a lock on it while it draws it, handles input and ticks;
  the script task holds it while scripts run. The engine calls back every
  thousand or so steps, and if the desktop is waiting, the lock is handed
  over and taken back, so the desktop waits for one step of a script,
  never for a whole one; a script that runs 8 s without returning is
  stopped. Clicks, keys and the scripts' requests (go there, submit this,
  scroll) cross in two rings, and `fetch()` goes out on a plain kernel
  task, through the browser's own requests (cookies, redirects), so no
  request blocks the page. Letting a page go - a new address,
  a closed tab - never waits: the task stops the script even mid-loop,
  frees the realm, waits for its requests, and frees the page.
- **The DOM** ([`kernel/web/dom.c`](kernel/web/dom.c)): the tree the HTML
  parser built, as scripts see it. The same node is always the same
  object. Node, Element, Text and the document with what pages use of
  them; attributes; inserting, removing and cloning; `innerHTML` and
  `outerHTML` through the same parser; `innerText`; a selector engine of
  its own for `querySelector`, `matches` and `closest` (every combinator,
  attributes, `:nth-child`, `:not`, `:is`, `:has`, `:checked` and more);
  `style` and `dataset` as objects whose every property is the element's;
  form fields; where a box was laid out (`getBoundingClientRect`,
  `offsetWidth`); `getComputedStyle`. Scripts run in document order, the
  deferred ones last; `<script src>` is fetched while the page loads, and
  scripts added later run when they arrive. After a change the page is
  styled and laid out again, at most once a frame, and `<noscript>` is
  hidden.
- **The browser's objects** ([`rootfs/usr/share/web/dom.js`](rootfs/usr/share/web/dom.js)),
  in JavaScript, run in each page's realm first: events (capture, target,
  bubble, `once`, `passive`, `on...` attributes and properties), what a
  click or a key does once the handlers have let it (follow the link,
  validate and submit the form, toggle the box, Enter in a field), timers
  and `requestAnimationFrame`, `fetch`, `XMLHttpRequest`, `URL`,
  `location` and `history`, `localStorage` (kept per origin in
  `~/.config/web/storage/`) and `sessionStorage`, `document.cookie` (the
  browser's own jar, HttpOnly cookies kept out), `navigator`,
  `matchMedia`, the observers, `MessageChannel`, `atob`,
  `structuredClone`, `TextEncoder`.

F12 shows the page's console over the bottom of the page; every line also
goes to the serial log as `[web] console.log: ...`. Scripts can be turned
off in `~/.config/web/scripts`: a line `off` for every page, or `off
example.com` for a site and its subdomains.

**Floating point in the kernel.** The rest of the kernel is built with
`-mgeneral-regs-only`, so it never touches x87 or SSE registers, and the
scheduler saves them only for programs. JavaScript numbers are doubles, so
`kernel/js/*.c` and `dom.c` alone are built with SSE. A task that calls
`sched_fpu_kernel()` gets a save area and is marked: its registers are then
loaded whenever it is switched to, not only on the way back to ring 3. The
argument, path by path, is in the comment above the FPU section of
[`kernel/sched/sched.c`](kernel/sched/sched.c): kernel tasks run only on
CPU 0, where the registers belong to one task at a time; a tick in the
middle of SSE code switches through `sched_switch`, which saves them first;
interrupt handlers are general-registers-only, so they cannot disturb
them; and the one door into SSE code, `dom_main`, is only called by
`script.c` after it has made sure of the registers.
[`tools/sse_check.py`](tools/sse_check.py) checks that last part on the
objects: of all the kernel's objects, only `script.c` calls into SSE code,
and only through `dom_main`.

**What it was tried on.** [`tools/webtest/`](tools/webtest/), served from the
host and opened at `http://10.0.2.2:8811/` with `drive.py --net`: a
counter, a todo list kept in localStorage, tabs, a form whose validation
blocks posting, `fetch()` and `XMLHttpRequest`, a `setInterval` clock and a
`requestAnimationFrame` animation (56 frames a second), each clicked
through with screenshots before and after; `selftest.html` runs 56 checks
of the DOM, events, timers and requests, and all 56 pass. React 18 and
jQuery 3.7, loaded from cdnjs, render and handle clicks. On Wikipedia the
scripts run (its contents list folds as it does in a browser, and it keeps
its settings in localStorage); with `off wikipedia.org` the page is as it
was. Hacker News and example.com run clean. DuckDuckGo's own page runs
until it needs its module scripts, and then sends the browser to its HTML
edition itself.

What is missing: `Proxy` and `with` (so Vue 3, which compiles templates
with both, does not start), module scripts, real typed arrays (an
approximation in dom.js serves the tables libraries build), pictures that
scripts add after load, canvas and media, and Shadow DOM. Layout after a
change is the whole page's, which is what an animation costs.

## The desktop

[`kernel/gui/`](kernel/gui/) puts a desktop on the framebuffer: windows with
rounded corners and soft shadows, a frosted top bar, a dock that magnifies
under the pointer and frosts whatever is behind it, notifications,
right-click menus, and a launcher - Super on its own, or Ctrl+Space - that
finds apps and files as you type.

The top bar has the clock in the middle (a click shows the month). On the
right are the processor's load and a power button (Restart, Shut Down), and
beside the load, the status: the song Music is playing, the network (three
bars, lit with an address, struck through with no card) and the sound (a
speaker, with as many waves as it is loud). The wheel over the status turns
the sound up or down; so do the volume keys, and as on a Mac a rounded
square of frosted glass shows it low in the middle of the screen - a
speaker and sixteen segments - for a second and a half
([`osd.c`](kernel/gui/osd.c)); the brightness shows there too, as a sun.
A click opens a panel that shows:
- the network's address, gateway, DNS, the traffic both ways and the card;
- a volume slider;
- the song, with back, play or pause and on, and a click on its title to
  bring Music forward.

**Compositing.** One task, `desktop`, owns the screen. It keeps a back buffer
and a list of damaged rectangles, and redraws each by painting the scene's
layers clipped to it: wallpaper, windows from the bottom up with their
shadows, the top bar, the dock, popups, the pointer. Under an opaque window
nothing is painted, so typing in the terminal recomposes its cells, not the
wallpaper behind them. The result is copied to the framebuffer.

**Drawing** ([`kernel/gfx/`](kernel/gfx/)) is integer arithmetic throughout,
since the kernel is built without the FPU's registers: premultiplied ARGB,
anti-aliased rounded rectangles, dithered gradients, a box blur, nine-slice
shadows, and a path rasterizer - signed-area accumulation, exact across and
16 times down - that draws both the icons and the text. Text is
[Inter](https://rsms.me/inter/), read from `/usr/share/fonts` at runtime by a
TrueType engine of our own: `glyf` outlines and composites, GPOS kerning,
glyphs placed to a quarter pixel and cached.

**Windows** move by their title bar, resize from any edge, maximize with a
double click or the green button, snap to a half of the screen when dragged
to its edge (or with Super and the arrows), and minimize into the dock.
Alt+F4 closes. Opening, closing and minimizing animate. Alt+Tab, held, shows
every window as it looks now, scaled down from its own pixels: Tab moves on,
Shift+Tab back, a click picks one, and letting go of Alt brings it to the
front, out of the dock if it was there. A quick Alt+Tab is the old switch
to the window behind ([`switcher.c`](kernel/gui/switcher.c)).

**The screen's size.** The firmware sets a video mode, and the kernel has no
way to change it once boot services are gone. So the choice is made in the
boot loader ([`boot/main.c`](boot/main.c)). It lists every mode the firmware
offers, from 800x600 to 2560x1600, and hands the list to the kernel. It also
looks on every FAT volume the firmware can read for `\.config\desktop`,
which on the home disk is the very file Settings writes, and sets the mode
its `display=` line asks for. Settings' Display page shows the sizes,
marks the one in use, and keeps the choice for the next start, with a
Restart button. Screens 2048 wide and more can also be shown at 200%: the
desktop is drawn at half the size and every pixel shown as four, the
pointer's position halved to match. That is sharp rather than smooth, since
nothing is redrawn at the higher density. Without a home disk the firmware's
own size is used, and `make check` keeps it.

**Dark or light.** Settings chooses between them, and the choice is kept.
The interface's colours are a palette read at run time, not constants, so
the switch redraws everything at once, its highlighting in Text included.
Translucent marks such as hovers and edges are drawn in an "ink" that is
white on dark and black on light. Pictures, web pages, the game and the
terminal's own themes keep their colours.

**The apps:** Terminal, as many windows as wanted, each with its own
shell (Super+Enter); Files (places, crumbs, a grid or a list, double
click to open; new folders and files, renaming in place, a Trash; anything
dragged onto a folder, a place or a crumb is moved there, or copied with
Ctrl held, across filesystems too); Text, an editor with up to eight files
as tabs (Ctrl+T, Ctrl+W, Ctrl+Tab), find (Ctrl+F: every match marked,
"3 of 12", Enter and Shift+Enter or F3) and replace (Ctrl+H, one at a
time or all), highlighting for C, shell and Markdown, undo and redo,
sharing the terminal's clipboard; Viewer, for pictures; Monitor (load over
the last minute, every task's share, the timer's health); Settings (dark or
light, wallpaper, accent colour, the terminal's theme, size and prompt,
the screen's size and scale - kept in `~/.config/desktop`); Claude; the
Store; Spotify; Feeds; Music; Weather; Clock; Calculator; About; Code, below;
and Comet.

**Claude** ([`app_claude.c`](kernel/gui/app_claude.c)) is a chat with
Claude, on the client in [`kernel/net/claude.c`](kernel/net/claude.c). It
connects to the person's **Anthropic account with an API key**: signing in
with a claude.ai account is not open to other programs - Anthropic's terms
keep that sign-in, and a Pro or Max plan's use, for its own apps - so nyrf
makes the key feel like signing in. With no key the app opens on **Connect
your Anthropic account** ([`connect.c`](kernel/gui/connect.c)), a sheet
with three ways in, one under the other:
- *Paste an API key.* The field shows dots, with an eye to show the key;
  Connect (or Enter) asks the API at once - `GET /v1/models`, which costs
  nothing - and says what it found in words: the organisation the key
  belongs to (the `anthropic-organization-id` header) and the models it
  reaches, or the API's own reason ("invalid x-api-key"). A key that
  cannot be checked because nothing answered is kept all the same, and
  said so: there may be no network yet.
- *Bring it on the USB stick.* The home partition is the FAT32 drive
  Windows shows as NYRF-HOME: a file `claude-key.txt` (or
  `anthropic-key.txt`, or either with the second `.txt` Windows adds) in
  its root is taken in at boot and whenever Claude or Code opens - the
  first `sk-ant-...` in it, alone, as `key=...` or `ANTHROPIC_API_KEY=...`,
  after a BOM or not - put into `~/.config/claude/config`, and the plain
  file deleted (`claude_key_import`). The app then shows the account,
  checked; a key the API refuses is not kept.
- *Get a key* opens console.anthropic.com/settings/keys in Web, and writes
  the address out too, for a phone.

Connected, the account sits at the bottom of the side, quietly:
"Anthropic account", a green dot, Connected and the key's last four. A
click shows the same sheet as the account - the key's last four, its
organisation, the models, where the key came from - with Replace key and
Disconnect. `claude key sk-ant-...` in the shell does the same as pasting.
Settings has a Claude page: Connected or not, Account and Disconnect, and
the model and effort new chats start with. Code uses the same key, and the
same sheet.
- **Chats** are listed down the side by day (Today, Yesterday, Previous 7
  days...), with New chat (Ctrl+N) and a search over titles and words
  (Ctrl+K). A right click renames or deletes one; a double click renames.
  A chat is named from its first message.
- **Writing.** The box grows with what is written; Enter sends, Shift+Enter
  starts a line. + attaches files from a picker: a text file goes in the
  message as text, a PNG or JPEG as an image block, base64 - halved and
  re-encoded first if it is over the API's 5 MB. Up in an empty box edits
  the last message.
- **Answers** stream in as they are written, laid out from their Markdown
  ([`markdown.c`](kernel/gui/markdown.c)): headings, bold, italic, struck,
  lists nested by indenting, quotes, tables with their alignment, rules,
  links (opened in Web), inline code, and fenced code coloured by language
  with a Copy button. Esc or the square stops one; what came is kept.
  Each answer can be copied; the last can be regenerated; under it are the
  model that wrote it and its tokens in and out, and the bar at the top says
  how many the chat holds.
- **Per chat**: the model (Opus 5.5, the default, Sonnet 5.5, Haiku 4.5 or
  Fable 5.1), the effort (default, low ... max; Haiku takes none) and
  Instructions, the system prompt.
- **When it goes wrong** the chat says what happened and what to do: no
  network, a key refused (with Change key), rate limited, overloaded, a
  refusal (`stop_reason` "refusal", with the API's explanation), or
  stopped before anything came; Retry asks again.
- **Kept** in `~/.config/claude/chats/`, a file a chat: one JSON object a
  line, the first saying what the chat is, each next one a turn. Claude's
  turns keep the content blocks the reply came with, thinking blocks and
  their signatures among them, so the next request sends them back byte for
  byte. The history only grows at its end: regenerating drops the last
  answer, editing drops the last message and what follows, and nothing in
  the middle is ever rewritten - which is what keeps those signatures
  valid. Two messages of the person's in a row, when the first had no
  answer, go as one turn. (The key moved from the file `~/.config/claude`
  to `~/.config/claude/config`, read from the old place once.)

The answer is fetched by a task of its own, which copies the chat's turns
and streams the text into a buffer; the window takes what has come every
50 ms and lays the answer out again at most ten times a second.
[`tools/mock_claude.py`](tools/mock_claude.py) stands in for the API in
tests: streaming, signed thinking, a refused key, a refusal, a long or slow
answer, an answer using most of Markdown, and pictures described back.
Every screen above was checked against it under QEMU; no request was made
to Anthropic.

**The Store** ([`app_store.c`](kernel/gui/app_store.c)) is where programs
are found: the packages of every source (see Packages, above) and the apps
built into nyrf, so it is also where Claude and Spotify are found.
- **Discover** opens with a carousel - Claude, Spotify, a game - then the
  apps built into nyrf and the packages by category (Games, Developer
  tools, Utilities, Internet), as cards with Get, Open or Update on them.
  Typing anywhere searches names, summaries and descriptions.
- **A package's page** has its icon, what it is, its category, version and
  size, Install (then Open and Remove, or Update when there is newer) with
  a bar that fills as it downloads, is checked and unpacks, its
  description and the details: versions, sizes, how it runs, what it
  needs, where from. A built-in app's page says what it needs - for
  Claude an Anthropic account, connected with an API key, for Spotify
  Premium and a device to play on - and opens it.
- **Installed** lists what is installed, each with Open and Remove, and
  Update when the indexes have newer; Update all does them all. Its
  sidebar entry carries the number waiting.
- **Sources** lists the indexes, each with a remove button, a field to add
  one, and Refresh now; above them, *Built into nyrf*, the packages that
  came with it (Packages, above), which is always there.
- **Without a network**, or when a source is not there, the Store says so
  in words, in a card above Discover and Sources - "You're offline", "No
  catalogue online yet" (a 404: the default source until a release is
  published), "The catalogue could not be reached" - and offers what came
  with nyrf, installed or ready to install; each source on Sources says
  the same of itself. It is never empty.

The work is a task of its own, one job at a time, its progress read every
tick. The indexes are fetched once a boot when the Store opens (after
DHCP, if it is quicker than that - and at once with no network card at
all); the built-in packages and their icons show before that is done. Icons come with the index and are kept
in `~/.local/var/pkg/icons`. A program made for the terminal (terminal=1)
opens in a new terminal with its command typed in; any other starts as the
launcher starts one. Claude and the Store are in the dock.

**Spotify** ([`app_spotify.c`](kernel/gui/app_spotify.c)) is a remote for
Spotify Connect. Spotify's audio is protected (Widevine), so nyrf cannot
play it; what it can do is what a phone's Spotify does for a speaker - say
what to play, where. It needs **Spotify Premium**, which Spotify requires
of anything that controls playback, and Spotify open on a phone, a
computer or a speaker.
- **Now playing**, along the bottom: the cover (a JPEG, decoded by
  `jpeg.c`), the title and artists, like and unlike, shuffle, back, play or
  pause, on, repeat (off, the list, the song), a bar to seek on that runs on
  by the clock between polls, the device it plays on and its volume. The
  devices button lists every device Spotify knows, and picking one moves
  the playing there.
- **Home** has what was played lately and your playlists; **Search** finds
  songs, albums, artists and playlists; a playlist's or an album's page
  lists its songs under its cover with a play button; **Liked Songs** and
  the **Queue** are pages too. A click on a song plays it in its context
  (the playlist or album) or with the list it is in; a right click adds it
  to the queue. Space plays and pauses, the arrows seek, Ctrl+F searches.
- **What plays shows in the top bar** as Music's song does, when Music is
  not playing itself, and the status panel's buttons control it.
- **When Spotify says no** the window says why: no device playing (with a
  Devices button), Premium needed (403), Spotify asking to slow down (429:
  it waits as long as Retry-After says, and asks again), the network, or a
  sign-in Spotify no longer takes. A 401 refreshes the access token and
  asks again.

**Signing in** needs a browser with JavaScript, which nyrf's has not, so it
is done once, on any computer, by
[`tools/spotify-login.py`](tools/spotify-login.py):
1. Make a free app at developer.spotify.com (Dashboard, Web API) with the
   redirect URI `http://127.0.0.1:8888/callback`, and copy its Client ID.
2. Run `python tools/spotify-login.py` (Windows is fine). It opens the
   browser at Spotify's sign-in, and Spotify sends the browser back to the
   script, which trades the code for tokens - the Authorization Code flow
   with PKCE, so there is no client secret to keep.
3. It writes `~/.config/spotify` (`client_id=` and `refresh_token=`)
   straight onto nyrf's home partition if it finds a volume labelled
   NYRFHOME, which Windows, macOS and Linux can all open. If not, it prints
   the two values: paste them into the Spotify window's sign-in page, or
   send the file over with `serve`.

From then on nyrf asks accounts.spotify.com for access tokens itself
(`grant_type=refresh_token`) and keeps the refresh token Spotify rotates
to. A task of its own does the talking - the window's commands in order,
the player's state every three seconds, the lists a page asks for, and
the covers rows show, fetched and decoded as they are wanted and kept in a
cache of 48 - and the window takes what has come every tick. A poll that
was read before a click was carried out is not let undo it.
[`tools/mock_spotify.py`](tools/mock_spotify.py) stands in for the Web API
and the accounts service, in their shapes - the token endpoint with both
grants, the player and its commands, devices, the queue, search, playlists,
albums, Liked Songs, and covers it draws as baseline JPEGs of its own - with
playback simulated, tokens that expire (`--token-life`), a free account
(`--free`), no device (`--no-device`) and 429s (`--rate`). Everything above
was checked against it under QEMU, and the login script against it with
curl as the browser; no request was made to Spotify.

**Markdown and text fields** are shared pieces: `md_layout()` turns
Markdown into runs and boxes at a width once, and `md_draw()` and
`md_hit()` draw them and find a link or a Copy button under the pointer, so
another app can show Markdown in a few lines. A fence left open, as in an
answer half written, is code to the end. Every prefix of a long sample was
laid out on the host at four widths, as a stream would, with no hang.
[`field.c`](kernel/gui/field.c) is a text field of one line or several,
wrapped where it is drawn: selection with Shift and the mouse, words with
Ctrl, the terminal's clipboard, and dots for a key. Text can be italic now
(`TEXT_ITALIC`): no italic face ships, so the outlines are leant by 12
degrees as they are drawn, and cached apart.

**Feeds** puts the news from the sites you follow into one list, newest
first. A feed is any address that answers with RSS 2.0, RSS 1.0 (RDF) or
Atom. You follow one by pasting its address at the bottom left, and stop
with the x beside it. The list is kept in `~/.config/feeds` and starts
with Hacker News, Lobsters, NPR, kernel.org and xkcd. A task of its own
fetches each feed and reads it where it lies. From every item or entry it
takes:
- the title;
- the link (Atom's `href`, `rel="alternate"` first);
- the date, RFC 822 or ISO 8601, turned into seconds since 1970 so that
  feeds can be mixed;
- one line of the summary, with CDATA opened, the HTML taken out and the
  entities resolved by the web engine's own decoder.

A click opens the story in Web, and ones already read fade. The feeds are
fetched again every half hour, or with R. A feed that fails says why.

**Clock** shows the time where you are, in large type, with the date and the
time zone. The zone is a fixed offset from UTC, stepped in half hours with
the - and + beside it (or set with `timezone UTC+2`). It is kept in
`~/.config/timezone`. The top bar, the calendar, the prompt and `date` all
follow it, while file times and certificate checks stay in UTC. Daylight
saving is not followed, because it changes by law and by year.

It also has alarms, a timer and a stopwatch:
- **Alarms.** Each has a time, the days it rings on (or once) and a label.
  You set the hour and minute with the arrows or the wheel.
- **Timer.** It counts down from 1, 3, 5, 10, 15 or 30 minutes, round a
  ring that empties. It can be paused and reset.
- **Stopwatch.** It times in hundredths of a second, with laps.

Alarms and the timer belong to the desktop
([`kernel/gui/alarms.c`](kernel/gui/alarms.c)), not to the window, so they
ring with Clock closed. A ring is a notification that stays while it rings,
plus the chime every two seconds for half a minute. It stops when you click
the notification, or click Stop or press Esc in Clock. Alarms are kept in
`~/.config/alarms`. One set to ring once turns itself off.

**Weather** takes a city and Enter, and shows the weather there now, the
next twelve hours and the next seven days. Each day's low and high sit on
one scale for the week, with the chance of rain where it is worth saying.
The window is the colour of the sky it describes, by day or by night. The
forecast is Open-Meteo's, which needs no key and no account. The name is
looked up with Open-Meteo's geocoding, then the forecast is fetched over
HTTPS by a task of its own, read with a JSON reader that builds no tree
([`kernel/lib/json.c`](kernel/lib/json.c)), and fetched again every fifteen
minutes. The place is kept in `~/.config/weather`.

**Sound** is Intel High Definition Audio
([`kernel/dev/sound.c`](kernel/dev/sound.c)). The controller is found on
PCI and its codec walked for an output pin and the converter behind it.
One output stream runs from boot: 48 kHz, 16-bit stereo, round a 64 KiB
ring. A task wakes every 5 ms and mixes 40 ms ahead of where the card is
reading. It mixes up to eight short sounds made at boot (Comet's, the
desktop's chime, `beep`) with one stream of music. A player writes the
music into a two-second ring, and the mixer takes it a frame at a time. It
can be paused, and flushed for a seek. `volume` sets how loud: the
level is heard as its square, so half way is a quarter of the loudness
(-12 dB), as an ear hears it, and a mute keeps the level for after.

**Music** plays the WAV and FLAC files in `~/Music` and `~/Downloads`, and
any opened from Files or with `open song.flac`. They are listed by title,
from the file's tags (a WAV's INFO list, a FLAC's Vorbis comment) if it has
them, or from its name and folder if not. A task of its own reads a song a
piece at a time where it lies and decodes it with
[`kernel/lib/audio.c`](kernel/lib/audio.c). WAV can be any PCM - 8, 16, 24
or 32 bits, integer or float, one channel or several, at any rate. The
decoded audio is turned into 48 kHz stereo with linear interpolation.

**FLAC** follows its specification (RFC 9639):
- the STREAMINFO and the Vorbis comment;
- frames found by their sync, with each header's CRC-8 checked;
- subframes that are constant, verbatim, a fixed predictor of order 0 to 4,
  or linear prediction of order up to 32;
- residuals Rice-coded in partitions, escapes included;
- the three stereo decorrelations;
- wasted bits;
- a CRC-16 over every frame.

The file is read through a 512 KiB window. A seek guesses the byte from the
fraction, finds the next frame whose header checks out, and decodes on from
there. The decoder's buffers are made only when something is decoded, so
scanning the library costs nothing. `play -t` decodes a file as fast as it
goes and checks the MD5 that every FLAC carries of its own audio. Files
made by the reference encoder (`flac -8`, LPC with mid/side; `flac -0`,
fixed) and by ffmpeg (24-bit stereo, mono) all match, and First Light's
22.5 s decodes in 13 ms. In the shell, `play song.flac` plays a file
through the sound card with a line showing where it is, and Ctrl+C stops
it. The window
shows what is heard as a line drawn as it is mixed, and a record that turns
in the song's colours. It has a bar to seek on, shuffle, repeat and a
volume slider. Space, the arrows, N, P, S and R work too. Closing the window
stops the music.

The home comes with one song, *First Light* (22 s). It was made, not
recorded, by [`tools/song.py`](tools/song.py): a plucked melody in D major
over a plucked bass, an arpeggio, a pad and a soft kick, in plain Python.
Played in QEMU with its sound recorded to a file, a test tone comes back as
it went in: 440 Hz left and 660 Hz right from a 44.1 kHz file, at the level
the volume says, with no gap. The same holds for 8-bit mono at 22 050 Hz,
float at 48 kHz, a pause and a seek.

**Pictures.** [`kernel/gfx/png.c`](kernel/gfx/png.c) decodes every kind of
PNG: grey, RGB and palette images, with or without alpha or `tRNS`, at every
bit depth from 1 to 16, interlaced or not. It encodes them too. Underneath
is [`kernel/lib/zlib.c`](kernel/lib/zlib.c): inflate for raw, zlib and gzip
streams, with a 9-bit lookup table for most Huffman codes, and checksums
checked. Deflate is LZ77 with hash chains, in one fixed-Huffman block.
Viewer opens a picture fitted to the window. The wheel zooms about the
pointer, a drag pans, a double click toggles actual size, and the arrows
step through the folder. Past 400% the pixels are drawn square. A task of
its own decodes the picture and builds mipmaps, so a large one never stalls
the desktop and never shimmers when drawn small. Its Wallpaper button sets
the picture, scaled to cover the screen, as the wallpaper, and it is still
there after a reboot. Print Screen, or Super+Shift+S, saves the screen to
`~/Pictures/Screenshot <date> at <time>.png`. The PNG is encoded by a
low-priority task, and a notification says when it is saved. `screenshot
[file]` does the same from the shell, with or without the desktop. The
codec was tested on the host against 208 generated images of every kind,
and against Python's zlib both ways.

**Comet** is the reference game the roadmap ends with, and the reason for
the kernel under it: its frame loop is a periodic task, woken by the
scheduler every 16 ticks, that draws each frame into a buffer of its own and
swaps it with the one on screen - never while the desktop is copying it.
The game shows its own timing as it plays: the frame rate, and how far the
worst of the last 128 frames was from its 16 ms.

**The terminal in a window.** The terminal emulator draws into any block of
pixels and reports what it changed, so its window's content is drawn by the
shell's own task and the desktop composes it like any other. The keyboard and
mouse go to the desktop, which handles its shortcuts and hands the terminal
what is the terminal's. COM1 still goes straight to the shell, so a script on
the serial line drives it whatever has the focus - which is how `make check`
still works. `desktop off` returns to the plain full-screen terminal.

### Code: nyrf's code editor, with Claude in it

**Code** ([`kernel/gui/app_code.c`](kernel/gui/app_code.c) and
[`kernel/gui/code/`](kernel/gui/code/)) is nyrf's code editor, laid out and
drawn in Facet, nyrf's design language ([DESIGN.md](DESIGN.md), section 6
has Code's own part): its text in JetBrains Mono, its glyphs its own
([`glyph.c`](kernel/gui/code/glyph.c)), line symbols drawn the way the rest
of the macOS-like desktop is - round ends and joins, rounded rectangles,
circles - and dots for state.
`code [file|folder]...` opens it from the shell, and Files has Open with
Code.

**The window.** Left to right: the editors, the drawers, the spine.

- *The spine* is a strip of modes down the right edge - Files, Find, Run
  and Claude at the top, Console and Settings at its foot - each a symbol
  with its name under it: a folder, a magnifying glass, a play triangle,
  the sparkle, a terminal's prompt, a gear. The open one's is in the
  accent, and a bar of the accent joins it to what it opened; problems
  show on the console as a red badge (yellow for warnings only), as the
  dock's would. It is on the right because the
  screen's rail is already on the left, and because code is ragged on the
  right: what the spine opens slides out over the space lines rarely
  reach, and the left edge of the text, where the eye returns on every
  line, never moves. Its top tile, the folder's initial, opens Quick Open.
- *The drawer* slides out from the spine with Files (the folder's tree:
  a dot before each folder, a ring shut and filled open, the
  selected row ink-4 with a bar of the accent), Find (in every file of the
  folder) or Run; Ctrl+B brings it out with the keys in it, Esc gives
  them back, Ctrl+B again puts it away. *The conversation* with Claude
  slides out beside it.
- *Chips*: each group's open files are chips in a row, the one in front
  with the accent's text and a line under it, an amber dot on one with
  unsaved changes, a cross under the pointer. At the row's right end, in
  the quietest text, where the file is: its folder, then the symbol the
  cursor is in.
- *The console* rises over the bottom of the editors as a sheet with its
  top corners rounded, its head a row of chips: Problems with their count,
  Output, a chip for each terminal and one to start another, References
  when there are some.
- *The status line* is not a bar: a quiet line under the editors - line
  and column, the language, UTF-8, the line ends, the indentation; at the
  right the problems - a red circle with a cross, a yellow triangle with
  an exclamation mark - with their counts, and Claude's sparkle with its
  state.

**The editor.** The text is a gap buffer with the start of every line
kept; undo and redo go by transactions, typing grouped, and a document
undone to where it was saved is clean again. Multi-cursors (Ctrl+D,
Ctrl+Shift+L, Alt+click, Ctrl+Alt+Up/Down), box selection (Shift+Alt+drag),
auto-closing and overtyped brackets and quotes, smart indent and dedent,
Ctrl+/ and Shift+Alt+A, Alt+Up/Down to move lines and Shift+Alt+Up/Down to
copy them, Ctrl+Shift+K, Ctrl+Enter, smart Home, word moves, Alt+Z for
wrap, folding by indent, brackets and Markdown headings (a dot in the
gutter, Ctrl+Shift+[ and ], Ctrl+K Ctrl+0 and Ctrl+K Ctrl+J), smooth
scrolling, a scrollbar marked with the cursors, the matches and the
problems, drag and drop of text, zoom; an overview strip of the whole file
beside the scrollbar if Settings ask for it. The gutter has at its left a
margin rail, where a line with a problem gets a dot - filled ember for an
error, an amber ring for a warning - then the numbers in the third
text tone; the line the cursor is on is a faint band of ink-2 with a bar of
the accent at the gutter's edge. Lines are coloured by tokenizers for C,
Python, JavaScript and TypeScript, JSON, Lua, Markdown (fenced code in its
own language), HTML (with its scripts and styles), CSS, shell and nysh,
Makefiles and x86 assembly, each line's state kept so an edit re-colours
from where it is. The colours are Code's own, from Facet's hues: keywords
in the accent's teal, storage words steel blue, types mint, functions by
brightness alone, strings sand, numbers and constants rose, the
preprocessor a muted lavender, comments slate, punctuation stepped back;
the light theme keeps the roles and darkens each hue. Brackets are coloured
in pairs, the one at the cursor matched, the indent guide it is in lit.

**Files, Find, the palette.** Files: new, rename and delete in place, drag
a file onto an editor, a menu with Run, Open in Terminal and Reveal in
Files, and the Outline of the file in front under the tree. Find across the
folder with regular expressions, case and whole words and replace in files.
Preview chips, drag a chip to reorder or to the other group, Ctrl+Tab in
recently used order, Ctrl+\ to split. The command palette (Ctrl+Shift+P) is
a card that drops from the chips at their left, the commands in sections -
Recent, File, Edit, Go, View, Console, Run, Claude, Settings - named once
where each starts, fuzzy, the matched letters in the accent, the keys in
plain text at the right; Quick Open (Ctrl+P, `:line`, `@symbol`), Ctrl+G,
Ctrl+Shift+O, Ctrl+T. Find in the file (Ctrl+F, Ctrl+H) is a shelf along
the bottom of the editor - "3 of 11", case, words, expressions, preserve
case - so that what is found is not under it. Settings are kept in
`~/.config/code/settings` with the names VS Code's settings.json uses, so
that the file reads as it would there, and the Settings page changes them -
each a row, its control at the right end. The open files, the layout and
unsaved text are kept in `~/.config/code/state` and `backups/` and come
back on the next start; auto-save; a question for unsaved changes. A file
changed on the disk is reloaded, or its chip struck through if it was
deleted; a binary file asks before it is opened as text; a file over
256 KiB is saved by a task of its own, and a full disk leaves the text
dirty and says so.

**The console: terminals, run, problems.** Ctrl+` raises the console with
nysh in it, as many as wanted, each a chip. F5 runs the file in front by its
language (cc for C, then the program; python, lua, nysh; a language whose
interpreter is missing says so), Ctrl+Shift+B runs make. A C file is
checked by `cc -fsyntax-only` when it is saved and when typing pauses - a
file with unsaved changes from a hidden copy beside it - on a task of
Code's own (`proc_run_captured`); `file:line:col: error:` lines become the
rail's dots, a stitched line under the range, hovers, and Problems
(Ctrl+Shift+M, F8 and Shift+F8): a row per problem with its severity's
mark, where it is, and what cc said.

**IntelliSense for C** ([`intel.c`](kernel/gui/code/intel.c)): a parser of
its own indexes the folder and `/usr/include` on a task - functions with
their parameters, prototypes, macros, structs, unions and enums with their
fields, typedefs, globals, locals by scope, the comment above each. From
it: the completion list as you type or with Ctrl+Space, ranked, each kind a
small tag with its letter (f a function, S a struct, T a type, # a macro,
v a variable, m a member), details and the comment (fields after `.` and
`->`, through typedefs and pointers), snippets with tab stops, signature
help with the parameter in bold, hovers, F12 and Ctrl+click, Alt+F12 to
peek, Shift+F12 for references, F2 to rename with a count first. Other
languages complete from the words in their open files.

**Claude** ([`ai.c`](kernel/gui/code/ai.c),
[`chat.c`](kernel/gui/code/chat.c)) is called through `claude.c` and the
Messages API, every request a job on a task of its own, streamed, with a
cancel flag. In Code facet-2, Facet's second accent, means Claude and
nothing else: its sparkle on the spine and in the status line, its
conversation, its suggestions. Without a key the drawer says what Claude
does here and has Connect, which brings up the connect sheet over the
window - the Claude app's, the same key.
- *Suggestions as you type:* half a second after typing stops, 6 KiB
  before the cursor and 2 KiB after go to `complete_model` at effort
  "low" for at most 256 tokens, with a system prompt asking for only the
  text to insert. It shows at the cursor in facet-2 at low contrast, a
  dotted line under it, as it streams, its further lines in a zone of
  their own marked at the gutter's edge; Tab takes it, Ctrl+Right a word
  of it, Escape puts it away; typing what it says takes that much; answers
  are kept by their context.
- *The conversation* (Ctrl+Shift+I or Ctrl+L) is a drawer from the spine:
  Claude's turns unboxed under its spark, the person's in ink-3 cards, the
  composer docked at the bottom with an arrow in a circle that sends. The file in
  front, the selection, the problems and @-mentioned files go as context;
  the answer streams as Markdown, code blocks with Copy, Insert and Apply
  (shown as a diff to accept); Stop, New, a model picker, a history per
  folder in `~/.config/code/chats/`; thinking blocks are kept and sent
  back.
- *Inline edits* (Ctrl+K): the selection rewritten as asked, in a card of
  Claude's over the lines, shown as a diff in the text - old lines ember,
  new ones leaf - until Ctrl+Enter or Escape. Explain, Fix (from a
  problem's hover too), Add Comments, Generate Tests and Summarize Changes
  are commands.
- *Signing in:* a card in the conversation takes an API key from
  console.anthropic.com (the link opens Web), tests it with a few tokens
  and keeps it in `~/.config/claude/config`. Errors - a key refused, no
  network, rate limits, a reply cut off - are said, never silence.

The conversation uses `model` and suggestions `complete_model`, both
`claude-opus-5-5` unless Settings changes them; `claude-haiku-4-5` is the
fastest for suggestions. [`tools/mock_claude.py`](tools/mock_claude.py)
stands in for the API in tests: `python tools/mock_claude.py --port 8791`,
then in nyrf `claude base http://10.0.2.2:8791` and any `sk-ant-test-` key.

**How fast.** Developer: Measure Typing Speed types 96 keys, each drawn in
full, and undoes them: in a C file of 5,000 lines, 1.4-2.6 ms a key with
1.0-1.9 of it drawing, 2.2-4.8 ms at worst; in a single 1.3 MB line of
JSON, 7 ms. A 14 MB file of 200,000 lines opens and scrolls; lines over
20,000 characters are drawn plain.

## Deadlines

**TSC-deadline.** When the processor has it (CPUID.1:ECX bit 24), each tick
is armed for an exact TSC time, `IA32_TSC_DEADLINE`, a whole number of
periods after the first. The APIC's own counter is not counted down. A tick
that runs late does not move the next one, and one that is a whole period
late counts the ticks it covered as lost and catches up. Without the
feature the periodic APIC timer stays, which is what `make check`'s qemu64
CPU uses. With `-cpu qemu64,+tsc-deadline` the boot says "by TSC deadline":
1000 ticks took 1000.109 ms by the HPET, and the median tick jitter at idle
fell from 377 ns to 98 ns.

**Earliest deadline first.** `sched_set_edf(period)` puts a periodic task in
the EDF band, priority 26. That band's ready queue is kept in deadline
order, so of its ready tasks the one whose period ends soonest runs. EDF
meets every deadline as long as the set needs no more than the whole CPU,
while fixed priorities can guarantee that only up to the Liu and Layland
bound, 83% for two tasks. Comet's frame loop is an EDF task. `edf` runs the
same two tasks (every 5 ms needing 2.0 ms, every 7 ms needing 3.5 ms, 90% in
all) under fixed priorities and then under EDF. Rate-monotonic misses task
B's deadlines, and EDF does not, though on a virtualised host both pick up
a few misses from the host's own scheduling. While a deadline task runs,
idle waits awake on `pause` instead of `hlt`. Waking a halted virtual CPU
goes through the host's scheduler, and that showed in the frames.

**Comet's frames, measured** (`comet stats`: every frame since the game
opened, against its 16 ms; QEMU under WHPX on a laptop; "load" is three
CPU-bound spinner tasks plus Wikipedia loading in Web):

| tick | load | frames | median | p99 | worst | over 1 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| periodic APIC | idle, halting | 873 | 79 µs | 4063 µs | 21.0 ms | 58 |
| periodic APIC | idle, polling | 873 | 1 µs | 327 µs | 2.2 ms | 2 |
| periodic APIC | load | 924 | 3 µs | 524 µs | 1.7 ms | 5 |
| TSC-deadline | load | 919 | 1 µs | 286 µs | 0.6 ms | 0 |

Under load the game task never waits for the CPU it needs: EDF puts it
ahead of everything but the hard real-time band. The tails are the host's.
QEMU's virtual CPU is a thread on Windows, and the worst frames are the
times Windows ran something else; under `-icount` the same frames are exact.

## What is measured

Each metric is a histogram ([`kernel/lib/histogram.c`](kernel/lib/histogram.c))
with 32 buckets per power of two, so a bucket is never wider than about 3% of
the values in it. Minimum and maximum are kept exactly, and the median and
99th percentile are read from the buckets. Recording a sample is one
increment, in raw TSC cycles.

| metric | from | to |
| --- | --- | --- |
| tick jitter | one tick handler entry | the next, minus the nominal interval |
| tick handler | the handler's first line | its last |
| rt wake latency | the tick the periodic task was due on | its first instruction after waking |
| rt period error | one periodic wake-up | the next, minus the intended period |
| input latency | the keyboard or serial interrupt | the shell taking the key |

Two maxima bound how late the **kernel itself** can make a tick, whatever runs
on it ([`kernel/time/stats.c`](kernel/time/stats.c)):

- **The longest interrupts-off section in task code.** `irq_save` and
  `irq_restore` time every outermost section, and the scheduler closes and
  reopens one that blocks across a switch, so time spent asleep is not
  counted.
- **The longest interrupt handler of any vector.** `interrupt_dispatch` times
  every one.

A tick can be held back by at most one of each. Tick error well beyond their
sum came from outside the kernel.

`bench` also checks the calibration end to end over its whole window. It
compares the TSC's elapsed time with the HPET's, and the ticks delivered with
the number of LAPIC periods that fit in the HPET's time. Ten seconds resolves
a calibration error that a 10 ms window cannot.

## Layout

| Path | Contents |
| --- | --- |
| `boot/` | the UEFI bootloader (POC 1): GOP, memory map, RSDP, ELF loading, `ExitBootServices` |
| `boot/system.c`, `menu.c`, `sha256.c` | the installed system and its slots; the boot menu; the hash slots are checked with |
| `kernel/arch/x86_64/entry.asm` | `_start`: boot page tables, the jump to the higher half |
| `kernel/arch/x86_64/gdt.c`, `tss.c` | our GDT and TSS, an IST stack for double faults |
| `kernel/arch/x86_64/idt.c`, `isr.asm` | 256 stubs; faults dumped, interrupts dispatched and timed; the context switch |
| `kernel/arch/x86_64/lapic.c`, `ioapic.c`, `pic.c` | the interrupt controllers |
| `kernel/mm/pmm.c`, `vmm.c`, `heap.c` | physical pages, our own page tables, `kmalloc` |
| `kernel/acpi/acpi.c` | RSDP/XSDT walk, checksums, MADT and HPET tables |
| `kernel/dev/hpet.c`, `pit.c`, `rtc.c` | the clock hardware |
| `kernel/time/timer.c` | calibration, the tick, lost-tick detection and catch-up, the clock API |
| `kernel/time/stats.c` | the named measurements and the kernel's delay bounds |
| `kernel/lib/histogram.c` | the histograms everything is measured with |
| `kernel/sched/sched.c`, `sched_test.c` | the scheduler, and its boot self-test |
| `kernel/dev/ps2kbd.c`, `ps2mouse.c`, `serial_input.c` | the keyboards and the mouse |
| `kernel/input/input.c` | the input queue they feed |
| `kernel/dev/serial.c`, `serial_tx.c` | the UART, and the ring and writer task in front of it |
| `kernel/term/terminal.c` | the terminal emulator: parser, cells, scrollback, drawing, pointer |
| `kernel/term/glyph.c`, `theme.c`, `font.c` | drawn glyphs, colour themes, font data |
| `kernel/shell/shell.c` | nysh: commands, plugins, history, aliases, pipes, the status bar |
| `kernel/shell/editor.c`, `prompt.c` | the line editor; prompt themes |
| `kernel/shell/ui.c` | drawing helpers: bars, sparklines, Braille, boxes, Powerline segments |
| `kernel/shell/cmd_*.c` | the commands, one file per group |
| `kernel/fs/vfs.c`, `ramfs.c`, `tar.c` | the VFS, the RAM filesystem at `/`, the initrd's unpacker |
| `kernel/fs/fat32.c`, `persist.c` | FAT32 with long names, any number of volumes; the home directory on a disk |
| `kernel/fs/sysvol.c` | the system partition on `/system`, `boot.cfg`, manifests, an update's try confirmed |
| `kernel/dev/ahci.c`, `nvme.c` | PCI configuration; SATA disks through AHCI, and NVMe drives |
| `kernel/dev/part.c` | GPT and MBR read and checked; partitions as block devices; which sectors may be written |
| `kernel/dev/xhci.c` | USB: the xHCI controller, keyboards, mice, tablets |
| `kernel/dev/xhci.c` | USB: the xHCI controller, keyboards, mice, tablets; class drivers' endpoints |
| `kernel/dev/usbnet.c` | USB network devices: CDC-ECM, CDC-NCM, RNDIS |
| `kernel/dev/usbstore.c` | USB storage: sticks and drives, Bulk-Only and SCSI, as disks |
| `kernel/dev/pci.c` | PCI: every function, through the bridges; claims and names, for lspci |
| `kernel/dev/bootlog.c` | the boot log: COM1 kept, written to `~/.log/boot-N.log` |
| `kernel/dev/iommu.c` | Intel VT-d, turned off if the firmware left it on |
| `kernel/dev/i2c_dw.c`, `i2c_hid.c` | Intel LPSS DesignWare I2C; HID over I2C, the touchpad, found through ACPI |
| `kernel/dev/hid.c`, `touchpad.c` | HID report descriptors; a precision touchpad's frames as a Mac's gestures |
| `kernel/dev/backlight.c` | the screen's backlight: Intel's display PWM, read, and its duty set |
| `kernel/gui/osd.c` | the volume and brightness overlay; the media keys |
| `kernel/shell/cmd_hw.c` | lspci, hwinfo, netinfo, usbnet, dmesg |
| `tools/test/*.c` | host tests: the RTL8168 against a simulated chip, the HID parser, the touchpad's gestures, the ACPI I2C search, WPA2's test vectors |
| `kernel/gfx/gfx.c`, `raster.c`, `ttf.c` | surfaces and drawing; paths; TrueType and text |
| `kernel/gfx/png.c`, `kernel/lib/zlib.c` | PNG both ways; inflate (raw, zlib, gzip) and deflate |
| `kernel/gfx/jpeg.c` | JPEG, baseline and progressive |
| `kernel/proc/proc.c` | processes: ELF loading, ring 3, system calls |
| `kernel/arch/x86_64/smp.c`, `ap_boot.asm` | the other CPUs: started, and given programs |
| `userland/` | the C library and the programs in `/bin` |
| `userland/bin/cc.c`, `cc/*.c` | cc: tokens, preprocessor, parser, code, objects and the linker |
| `userland/bin/c.c`, `make.c`, `as.c` | the C shell, make, the assembler |
| `rootfs/usr/lib/nyrf/`, `rootfs/usr/include/` | the C library cc compiles into every program, and its headers |
| `rootfs/usr/src/tests/` | cc's tests, and `run.c`, which runs them on nyrf |
| `tools/host/` | cc built on Linux, and `nyrfemu`, which runs nyrf's programs there |
| `userland/lang/` | what the interpreters share: the collected heap, exact float text and functions, the platform |
| `userland/python/`, `rootfs/usr/lib/python/` | Python: parser, compiler, machine, objects; the modules written in Python |
| `userland/lua/` | Lua 5.4: parser, bytecode, machine, libraries |
| `rootfs/usr/share/py-tests/`, `lua-tests/` | each language's tests, with what the reference printed |
| `kernel/web/html.c`, `css.c`, `layout.c` | the web engine: tree, styles, boxes |
| `kernel/web/fetch.c`, `cookie.c` | every request a page makes: redirects, the cache, cookies |
| `kernel/gfx/image.c`, `gif.c`, `webp.c`, `svg.c` | pictures by their bytes: GIF, WebP, SVG and ICO |
| `kernel/gui/web_pages.c`, `web_store.c` | Web's own pages; its history, zoom and downloads |
| `kernel/web/script.c`, `dom.c` | pages' scripts: their task, the lock and the rings; the DOM |
| `rootfs/usr/share/web/dom.js` | the browser's objects for scripts: events, timers, fetch, location, storage |
| `kernel/js/*.c`, `include/kernel/js.h` | the JavaScript engine: parser, compiler, VM, collector, built-ins |
| `userland/bin/js.c` | `js`: scripts, a REPL, and the test runner |
| `kernel/net/*.c`, `kernel/lib/crypto.c`, `pubkey.c` | the network stack and its cards (e1000, RTL8168), TLS 1.3 and 1.2, certificates |
| `kernel/net/wifi/station.c`, `frames.c` | the 802.11 station: scanning, joining, staying joined, remembered networks; management frames |
| `kernel/net/wifi/eapol.c`, `wpa_crypto.c`, `data.c` | WPA2's handshakes; its cryptography and test vectors; data frames, CCMP and the `wifi` card |
| `kernel/net/wifi/hwsim.c` | the simulated radio: QEMU's RTL8139 as a wire to `tools/wifi_ap_sim.py` |
| `kernel/gui/wifi_menu.c` | the top bar's Wi-Fi icon and menu, the password dialog |
| `kernel/shell/cmd_wifi.c` | `wifi`: scan, join, leave, on, off, known, forget |
| `kernel/gui/gui.c`, `wm.c`, `desktop.c` | the compositor; windows; wallpaper, top bar, dock, toasts |
| `kernel/gui/launcher.c`, `icons.c`, `widgets.c` | the launcher; icons; the pieces apps share |
| `kernel/gui/app_*.c` | the apps, one file each |
| `kernel/gui/apps.c` | every app, in one list |
| `kernel/gui/userwin.c`, `entries.c` | programs' windows; the `.app` entries of programs the desktop can start |
| `kernel/net/claude.c` | Claude, over the Messages API, streamed; a key checked, or taken in from `claude-key.txt` |
| `kernel/gui/connect.c` | Connect your Anthropic account: the sheet Claude and Code share |
| `userland/include/gui.h`, `userland/lib/gui.c` | a program's side of its window: events, drawing, text, sound |
| `userland/apps/` | programs of more than one file |
| `userland/apps/outbound/` | Outbound, the driving game, and its software renderer |
| `kernel/gui/code/*.c` | Code's parts: the text, languages, the editor, find, the side bar, the palette, the panel, problems, IntelliSense, Claude |
| `tools/mock_claude.py` | a stand-in for the Messages API, for testing the Claude clients without a key |
| `rootfs/` | what the initrd holds: start-up files, the home directory, fonts - and, built, the packages in `/usr/share/packages` |
| `kernel/shell/arith.c` | `$(( ))`: a precedence-climbing evaluator for 64-bit integers |
| `kernel/lib/fmt.c`, `string.c` | a freestanding `vsnprintf`; `mem*` and `str*` |
| `kernel/lib/json.c` | JSON read where it lies: paths into it, numbers without floating point |
| `kernel/lib/audio.c` | WAV and FLAC decoded where they lie, and a player's feed at another rate |
| `include/kernel/*.h` | one header per module, each explaining its part |
| `tools/check.py` | the test harness behind `make check` |
| `tools/bdf2c.py` | generates `font.c` from BDF fonts |
| `tools/homefs.py` | reads `home.img`, the FAT32 home disk, on the host |
| `tools/drive.py` | boots the ESP under WHPX and drives a session: commands, keys, the pointer, screenshots |
| `tools/wifi_ap_sim.py`, `wifitest.py` | simulated access points and their LAN; `make check-wifi`'s end-to-end test |
| `tools/mock_claude.py` | a stand-in for the Messages API, for tests |
| `tools/nyrfimg.py` | GPT and FAT32 images made, read and checksummed; manifests; the USB image |
| `tools/installtest.py`, `fakeboot.c` | `make check-install`, and the stand-in for other systems' loaders |
| `tools/install-windows.ps1`, `uninstall-windows.ps1`, `install-linux.sh` | the installers |

## Building and running

The toolchain is the same as POC 1's; see [`poc1/README.md`](../poc1/README.md).
On Windows, an MSYS2 install whose UCRT64 environment is out of date may refuse
to install `clang` and `qemu` without a full system upgrade, because new
packages replace `gcc-libs`. The CLANG64 environment installs cleanly next to
it:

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
make TOOLCHAIN=zig check       # ten scripted sessions, every criterion judged
make TOOLCHAIN=zig check-hw    # the same sessions on the real CPU (whpx / kvm)
make TOOLCHAIN=zig check-boot  # ten plain boots to the shell
make TOOLCHAIN=zig jitter      # one boot on a simulated clock: the self-tests' numbers
make TOOLCHAIN=zig dist        # a release in dist/: kernel, initrd, loader, manifest, USB image
make TOOLCHAIN=zig check-install  # installed, in QEMU: menu, home, update, rollback, NVMe
```

`run-fat` and `run` connect COM1 to the terminal they are started from, so the
shell can be used from there as well as from the QEMU window. They use KVM
when `/dev/kvm` is there - the desktop draws on the CPU and is much smoother
for it - and attach `home.img`, made blank the first time, for the home
directory to be kept on. On Windows the
Makefile passes QEMU an explicit `TEMP`. A native program started through the
MSYS2 runtime can receive an empty one, and QEMU's writable virtual FAT then
fails with "Permission denied" on `C:\`.

The fault paths are tested by building one in:
`make run-fat KERNEL_CFLAGS_EXTRA=-DNYRF_TEST_FAULT=n`. It provokes one of six
faults and must end in a register dump:

1. a divide by zero
2. a write to an unmapped address
3. a write into kernel code
4. a jump into kernel data
5. a null pointer read
6. a task's stack overflow, which lands in the double fault handler on its own
   stack

## How it is tested

**On every boot**, each layer runs its self-test, and the boot halts on any
failure:

- **Memory:** the PMM allocates and frees, and the VMM checks its
  permissions. The heap exercises its size classes and guard pages.
- **Interrupts and timing:** the LAPIC delivers an IPI to itself, and the
  histogram is checked against known answers. The timer counts a second of
  ticks against the HPET.
- **The scheduler:**
  - three equal tasks must share 600 ticks exactly
  - a periodic task must keep its releases, and have a deadline overrun
    reported
  - a switch is timed with 2 tasks ready and with 32

**`make check`** runs ten complete sessions with
[`tools/check.py`](tools/check.py), using nothing but the Python standard
library. Each one boots the kernel headless, with COM1 on one TCP socket and
the QEMU monitor on another, and uses the shell the way a person would:

1. It waits for the prompt, which boot, calibration, the self-tests and the
   scheduler all had to reach. It reads the kernel's TSC timestamps for kernel
   entry and prompt, and the self-tests' own duration. Prompts and command
   output are found by their OSC 133 marks (see
   [the terminal](#the-terminal)), never by matching prompt text, so changing
   the prompt theme cannot break the harness.
2. It starts three spinners, then **types a command on the emulated PS/2
   keyboard** through the monitor's `sendkey`, and waits for the answer on
   COM1. With the CPU saturated, the shell gets to answer only if preemption
   works.
3. It runs `bench 10` and parses its `bench-result` line.
4. It checks the serial log for exceptions, fatal errors and stray interrupts.

The tenth run also saves `build/screen.png`.

**By hand, or by script.** [`tools/drive.py`](tools/drive.py) boots
`build/esp` under WHPX and runs a list of steps: shell commands over COM1
with their output read back by the OSC 133 marks, keys on the PS/2
keyboard, the pointer moved and clicked through QMP, screenshots. It is
how the desktop's apps are tried: `python tools/drive.py --net "cmd:open
web" sleep:3000 shot:web`. Each session takes a free host port for the
guest's 8080, so several run side by side.

**`make check-wifi`** checks Wi-Fi, which QEMU cannot give a guest: WPA2's
cryptography against its published test vectors on the host, then three
boots with a simulated radio and access points, 35 checks from a scan to
a reboot that rejoins by itself (see [Wi-Fi](#wi-fi)). It runs under the
host's hypervisor, not `-icount`: the access points are a program on the
host, and the guest's clock has to keep the host's pace for their
timeouts and its own to mean anything.

**Why under `-icount`.** Without it, the guest's clocks are the host's
clocks, and a desktop OS delivers timer events to an emulator late whenever it
likes, so a tick-jitter test would measure the host. With
`-icount shift=0,sleep=off`, virtual time advances exactly one nanosecond per
guest instruction and idle time is skipped. The TSC, the HPET and the LAPIC
timer all run on that one timebase, so any jitter or lost tick left in the
numbers was put there by the kernel, which is the thing under test. The cost is
that the absolute times are those of a 1 GHz machine that runs one instruction
per nanosecond, not of real silicon. That is what `make check-hw` is for.

## Success criteria

Each criterion comes with a measurement that leaves no room for
interpretation, in the spirit of POC 1's table:

- **1–4 are functional**, and judged in every mode.
- **5–8 are timing.** They are judged under `-icount`, and on hardware they
  are reported but not judged, for the reason above.
- **9 and 10** are POC 1's stability and consistency criteria, kept.

Criterion 1 is timed by the kernel's own clock, not the host's. Under `-icount`
wall time measures how fast the host emulates, not anything the kernel does.
So the kernel logs the TSC at entry and at the prompt, and the criterion
judges the difference. The boot self-tests are a deliberate two seconds of
ticks and tasks. They are timed separately and set apart.

| # | Goal | Criterion |
| - | --- | --- |
| 1 | boots to a shell | kernel entry to shell prompt within 1 s, by the machine's own TSC, self-tests apart |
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

Measured on 2026-12-23 with QEMU 11.2 and its bundled OVMF,
`-machine q35 -m 512M -cpu qemu64`, on Windows 11 with an Intel Core
i5-1235U.

### `make check`: deterministic time, ten runs, **10/10 passed**

These are runs of the tree with the desktop: the paging kernel, its timer
and scheduler, POC 2's clock work, input, terminal and shell, the filesystem,
and the compositor running throughout. Apart from the host's wall-clock time,
the numbers were the same in all ten. The desktop costs boot about 170 of
those 235 ms - fonts, the wallpaper, the first frame - and nothing measurable
in the timing criteria: it never keeps interrupts closed for more than a few
dozen instructions.

| # | Goal | Measured | Pass |
| - | --- | --- | --- |
| 1 | boots to a shell | 235 ms from kernel entry to prompt, the desktop included, plus 1.73 s of boot self-tests | yes |
| 2 | input under load | answered | yes |
| 3 | preemption is fair | 33.3% / 33.3% / 33.3% | yes |
| 4 | period kept | 2001 wake-ups in 10 s at 5 ms | yes |
| 5 | calibration | TSC +0 ppm; ticks 0 to +100 ppm, at most one tick in 10 000, against the HPET | yes |
| 6 | no tick lost | 10 000 delivered, 0 missed; tick error 0.0 µs at p99 and at max | yes |
| 7 | real-time task on time | 0 overruns; wake-up latency 0.4 µs at p99 and at max | yes |
| 8 | kernel's own delay | interrupts off at most 0.2 µs; longest handler 0.2 µs | yes |
| 10 | consistent | ten out of ten | yes |

The bound in criterion 8 is read at the end of `bench`'s window. An earlier
version read it after printing the statistics, and copying the histograms to
print them was then the "longest section", at 2.6 µs. These histograms have
32 buckets per power of two, four times as many as POC 2's.

Under `-icount` one nanosecond is one instruction, so these numbers also count
work:

| what | instructions |
| --- | --- |
| a timer interrupt, its switch included | about 200 |
| from the tick to the real-time task's first instruction | about 400 |
| a switch, in the scheduler's self-test, with 2 or with 32 tasks ready | about 340 |

The switch takes the same either way, which is what O(1) is supposed to mean.

The standalone POC 2 tree passed `make check` 10/10 and `make check-hw` 5/5.
It also passed a five-minute `bench` on WHPX: 60 001 real-time wake-ups at
4.5 µs p99, and spinner shares between 33.1% and 33.4%. Those runs are in
this repository's history; the merged tree is measured anew.

## Status

The merged tree passes every criterion under deterministic time. A run on
bare metal is still outstanding, as in POC 1: outside any hypervisor, the
tick-jitter numbers would finally be the kernel's alone.

## What it deliberately is not

- **Kernel tasks are not isolated.** Programs in `/bin` run in ring 3, each
  in its own address space. The kernel's own tasks, the shell and the
  desktop, are threads in the kernel's address space, and a fault in one of
  them halts the machine.
- **One CPU for the kernel.** Programs use every core, but kernel code runs
  only on CPU 0, so "interrupts off" can stay its lock. A program that makes
  many system calls pays about 2 µs for each one CPU 0 answers. A kernel that
  runs everywhere would need real locks throughout, which is open question ג
  of the research document.
- **Still a tick.** TSC-deadline arms each tick for an exact time, but there
  is a tick every millisecond: the kernel is not tickless.
- **IPv4 only, and TCP's simple half.** No IPv6, no IP fragments, no TCP
  window scaling (64 KiB in flight), no out-of-order queue (a segment past
  a gap is dropped and sent again).
- **Shell commands are not processes.** Builtins are functions in the shell
  task and apps are callbacks on the desktop's. Only `/bin` programs run in
  ring 3, which is why a pipe is an output capture and not a channel between
  programs.
- **FAT32 only, and no partitioning.** Partition tables are read, never
  written: nyrf's own two partitions are made by the installers, with
  Windows' or Linux's own tools, and an NTFS or ext4 partition is listed but
  not opened. FAT has no owners or permissions, and its times are local time
  to everyone else; here they are UTC.
- **The loader is not updated by `update`.** It lives on the ESP, which nyrf
  never writes; a new loader is installed by running the installer's step
  again by hand.

## Third-party data

The RTL8852BE driver in [`kernel/dev/rtw89/`](kernel/dev/rtw89/) is a port
of Linux's rtw89 driver (v6.12), Copyright (c) 2019-2024 Realtek
Corporation, dual-licensed by Realtek GPL-2.0 OR BSD-3-Clause and used here
under the BSD-3-Clause terms, whose text is in
[`rtw89.h`](kernel/dev/rtw89/rtw89.h); each ported file carries Realtek's
copyright. Its firmware, `rtw8852b_fw-1.bin` in
[`rootfs/lib/firmware/rtw89/`](rootfs/lib/firmware/rtw89/), is Realtek's
from linux-firmware, redistributable under the licence beside it,
`LICENCE.rtlwifi-firmware.txt`.

The root certificates in `rootfs/etc/ssl/certs.pem` are Mozilla's CA list,
as the p11-kit/ca-certificates packages distribute it, under the Mozilla
Public License 2.0.

The terminal fonts are Spleen 8x16, 12x24 and 16x32 by Frederic Cambus, BSD
2-Clause licensed (https://github.com/fcambus/spleen). The 1022 code points
the three sizes share are included, and
[`kernel/term/font.c`](kernel/term/font.c) carries the copyright notice and
licence. Regenerate it with
`python3 tools/bdf2c.py spleen-8x16.bdf spleen-12x24.bdf spleen-16x32.bdf > kernel/term/font.c`.

The desktop's typeface is Inter by Rasmus Andersson, under the SIL Open Font
License 1.1 (https://github.com/rsms/inter). The Regular, SemiBold and Light
TrueType files are in [`rootfs/usr/share/fonts/`](rootfs/usr/share/fonts/),
with the licence beside them.

The VP8 tables in [`kernel/gfx/webp_tables.h`](kernel/gfx/webp_tables.h) -
the coefficient probabilities, their updates, the quantiser steps and the
mode trees - are taken by a script from RFC 6386, which publishes them, with
its reference decoder, under a BSD-style licence.

Last Ember's fonts are Tiny5 (The Tiny5 Project Authors,
https://github.com/Gissio/font_tiny5) and Jersey 15 (The Soft Type Project
Authors, https://github.com/scfried/soft-type-jersey), both under the SIL
Open Font License 1.1. [`fontdata.c`](userland/apps/lastember/fontdata.c)
holds their glyphs as bitmaps, made by `python3 tools/pixfont2c.py
Tiny5.ttf Jersey15.ttf`, with the licence beside it in
[`OFL.txt`](userland/apps/lastember/OFL.txt).
Code's editor font is JetBrains Mono by JetBrains, under the SIL Open Font
License 1.1, in [`rootfs/usr/share/fonts/`](rootfs/usr/share/fonts/) with
its licence. Code's glyphs and colours are its own (DESIGN.md).

The colour themes other than `nyrf` follow the published palettes of
Catppuccin (MIT), Tokyo Night (Apache-2.0), Gruvbox (MIT), Nord (MIT),
Dracula (MIT), Rosé Pine (MIT), Atom One Dark (MIT), Kanagawa (MIT) and
Everforest (MIT); each is credited by `theme`.
