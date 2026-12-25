# nyrf OS

An x86_64 operating system built from scratch — bootloader, kernel and every
layer underneath — booted through UEFI and written in C and assembly. Year
project, Magshimim.

![The desktop](project/desktop.png)

The core is the project: bootloader, memory, interrupts, scheduler, terminal
and shell. The desktop, browser, networking and compiler on top are extras,
built with AI agents for fun.

The goal is to implement, from the ground up, the layers every modern operating
system rests on: from power-on (UEFI), through the kernel, memory management
and scheduling, down to input and output drivers — and to see how far overhead
can be cut to get a system that is lean, fast and consistent in its timing.

What makes the project technically distinct is that **timing consistency**, not
raw compute, is the requirement that drives every other design decision. A
general-purpose kernel that runs processes is not meaningfully different from
any other hobby OS; deterministic scheduling and direct I/O access being the
organising constraint is what makes this one its own thing.

## Repository layout

| Path                  | Contents                                              |
| --------------------- | ----------------------------------------------------- |
| [`poc1/`](poc1/)      | **POC 1** — UEFI boot, ELF kernel handoff, framebuffer |
| [`project/`](project/) | the OS source tree: paging, heap, **POC 2**'s calibrated clock, preemptive scheduler and terminal, files, and a desktop |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | how the pieces fit together, as diagrams |
| [`docs/`](docs/)      | project initiation and research/POC documents          |

## POC 1

The first proof of concept is complete and **passing** on QEMU + OVMF — all
eight success criteria met, 10 runs out of 10. It lives in [`poc1/`](poc1/),
with its own README covering the flow, the build and the measured results.

In one line: our own UEFI application comes up on a bare machine, takes the
screen and the memory map from the firmware, loads an external ELF kernel,
leaves boot services, and hands control to that kernel — which draws a test
pattern straight into the framebuffer.

```sh
cd poc1
make          # build BOOTX64.EFI, kernel.elf and the bootable disk image
make run      # boot it in QEMU with OVMF and a serial log on stdout
```

It attacks the riskiest part of the project rather than the largest one. A
memory manager and a scheduler are complex but predictable; the UEFI handoff is
where we depend on firmware behaviour we do not control. If it fails, we want
to know in week two, not in month six.

## POC 2

The second proof of concept is the OS source tree itself,
[`project/`](project/), built on its descriptor tables, page tables and heap.
It finds the hardware
through ACPI, calibrates the TSC and the LAPIC timer against the HPET, and
runs a 1 kHz tick that timestamps every interval. A preemptive scheduler on
top chooses the next task in constant time and switches by swapping one
interrupt frame for another. A terminal emulator drawn on the framebuffer, and
nysh, a shell with oh-my-zsh's comforts built in, drive and measure both. The
shell is fed by the PS/2 keyboard and mouse and by the serial line.

```sh
cd project
make TOOLCHAIN=zig run         # boot to the desktop
make TOOLCHAIN=zig check       # ten scripted runs, every criterion judged
```

On top of it now sits a system to use: a filesystem, filled at boot from an
initrd; a desktop with a compositor, windows, a dock, a launcher and apps of
its own - Files, a text editor, Monitor, Settings, Calculator - with text in
Inter drawn by a TrueType engine of our own; and a home directory kept on a
second disk, so it is still there after a reboot. The timing criteria held
through all of it: ten runs out of ten.

This is the point at which the project's metric, timing consistency, can be
measured at all. `bench` puts three tasks that never yield on the CPU, runs a
periodic real-time task alongside them, and reports tick jitter, wake-up
latency and the kernel's own interrupts-off bound. The README in `project/`
has the criteria and the measured results.

## Roadmap

POC 1 stops at a kernel that has booted and drawn one frame. In order after it:

1. our own GDT and IDT — the precondition for handling any interrupt
2. a physical memory manager over the memory map POC 1 already collects
3. the Local APIC timer and its calibration

The third brings us to the point where we can start measuring the metric the
whole project is judged on: timing consistency. All three are done in
`project/`, together with our own page tables, a heap, a first scheduler and
a terminal: POC 2.

The double-buffered graphics layer came next, and grew into the desktop.
Beyond that: a USB HID input path for keyboard and gamepad, a filesystem on
disk, user mode, and the deterministic scheduling policy itself, on top of
POC 2's mechanism.
