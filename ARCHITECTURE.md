# nyrf OS - architecture

How the pieces fit together and what every file is for.

The diagrams below are [Mermaid](https://mermaid.js.org/). GitHub renders them as
real diagrams, but the source is plain text inside the code fence, so a new file
is one line to add and the whole thing stays in version control. Edit the text,
not an image.

---

## Boot flow

Which file is running, from power-on to the shell.

```mermaid
flowchart TD
    PWR([power on]) --> FW["UEFI firmware<br/>POST, PCIe, ACPI tables"]
    FW -->|"loads EFI/BOOT/BOOTX64.EFI<br/>from the FAT32 ESP"| EFI

    subgraph BOOTL["Bootloader - firmware is still alive"]
        direction TB
        EFI["<b>boot/main.c</b> - efi_main<br/>disable watchdog, init UART<br/>locate GOP, read memory map, find RSDP<br/>open kernel.elf on the ESP"]
        EFI --> ELF["<b>boot/elf.c</b><br/>validate ELF64, place every PT_LOAD at p_paddr<br/>zero the gap between p_filesz and p_memsz"]
        ELF --> BI["fill <b>boot_info_t</b><br/>framebuffer, memory map, RSDP"]
    end

    BI --> EBS{{"ExitBootServices<br/>retry up to 3x on a stale map key"}}
    EBS -->|"jump, RDI = boot_info_t*"| ENTRY

    subgraph KERNEL["Kernel - bare metal, no way back"]
        direction TB
        ENTRY["<b>kernel/arch/x86_64/entry.asm</b><br/>_start at 0x100000: boot page tables,<br/>jump to 0xFFFFFFFF80xxxxxx, own stack"]
        ENTRY --> KMAIN["<b>kernel/main.c</b> - kernel_main<br/>GDT/TSS/IDT, check the magic"]
        KMAIN --> MM["<b>kernel/mm/</b><br/>PMM bitmap, own page tables (CR3), heap"]
        MM --> IRQ["<b>acpi/acpi.c, arch/x86_64/pic.c, lapic.c</b><br/>MADT, PIC masked, Local APIC enabled"]
        IRQ --> TICK["<b>dev/hpet.c, time/timer.c</b><br/>calibrate against the HPET (or PIT), 1000 Hz tick,<br/>jitter statistics, lost-tick catch-up"]
        TICK --> SCHED["<b>sched/sched.c</b><br/>kernel_main becomes a task,<br/>idle task, self-test"]
        SCHED --> DEV["<b>arch/x86_64/ioapic.c, term/, dev/ps2kbd.c, ps2mouse.c, serial_input.c</b><br/>IO APIC, the terminal on the framebuffer,<br/>keyboard, mouse, COM1 as a second keyboard"]
        DEV --> SHELL(["<b>shell/</b> - nysh<br/>main ends; the shell drives and measures"])
    end

    SER["<b>kernel/dev/serial.c</b><br/>COM1, polled"]
    SER -.->|"linked into both halves"| EFI
    SER -.-> KMAIN
```

The kernel runs at a different address than it was loaded at: loaded at
physical `0x100000`, linked at `0xFFFFFFFF80100000`. `_start` is the only code
that runs low, and only long enough to map the high half.

The dotted lines are the point worth remembering: `serial.c` is compiled into
both halves, because it is the only output channel that survives
`ExitBootServices`. Everything else on the left of that diamond is gone
afterwards.

---

## Build flow

Which source becomes which binary, and with which toolchain.

```mermaid
flowchart LR
    subgraph S1["Bootloader sources"]
        BM["boot/main.c"]
        BE["boot/elf.c"]
        SC1["kernel/dev/serial.c"]
    end

    subgraph S2["Kernel sources"]
        KM["kernel/main.c"]
        SC2["kernel/dev/serial.c"]
        EA["kernel/arch/x86_64/entry.asm"]
    end

    BM --> EFIAPP
    BE --> EFIAPP
    SC1 --> EFIAPP
    EFIAPP["<b>BOOTX64.EFI</b><br/>PE32+, Microsoft x64 ABI"]

    KM --> KELF
    SC2 --> KELF
    EA --> KELF
    KELF["<b>kernel.elf</b><br/>ELF64, System V ABI<br/>fixed at 0x100000"]

    LD["kernel/link.ld"] -.->|"-T"| KELF
    UH["include/uefi.h"] -.-> EFIAPP
    BIH["include/bootinfo.h"] -.->|"compiled under both ABIs"| EFIAPP
    BIH -.-> KELF

    EFIAPP --> IMG[("nyrf-os.img<br/>GPT + FAT32 ESP")]
    KELF --> IMG
    IMG --> QEMU(["make run<br/>QEMU + OVMF"])
```

Two compilers, two ABIs, one shared header. That is why `bootinfo.h` is packed
and carries `_Static_assert` on every field offset.

---

## What each file does

### Build

**`Makefile`**

- Compiles the tree twice, once per ABI, and links both binaries.
- Builds the GPT disk image and the QEMU targets (`run`, `run-fat`, `debug`, `check`, `check-hw`, `check-boot`, `check-fat`, `jitter`). `check` and `check-hw` run `tools/check.py`, which drives whole shell sessions.
- Picks a toolchain with `TOOLCHAIN=gcc|clang|zig`. `zig` is the one that works on Windows, because mingw binutils cannot emit ELF and MSYS2's LLD is built COFF-only.
- Source lists are globbed, so a new `.c` or `.asm` anywhere in the tree needs no edit here.

### Shared

**`include/uefi.h`**

- The roughly sixty UEFI types and protocol structures the bootloader actually touches, transcribed from the UEFI 2.10 spec.
- Vendored instead of pulling in gnu-efi or POSIX-UEFI, so the build has no download step.
- Bootloader only. The kernel never includes it.

**`include/bootinfo.h`**

- Defines `boot_info_t`, the single structure the bootloader hands to the kernel.
- Carries the framebuffer (base, size, width, height, stride, pixel format), the memory map (pointer, size, descriptor size) and the ACPI RSDP.
- Everything in it is collected *before* `ExitBootServices`, because afterwards there is no firmware left to ask.
- Compiled under two different ABIs, so it is packed and every field offset is pinned with `_Static_assert`. An edit that moves a field breaks the build instead of garbling the screen.

**`include/kernel/serial.h` + `kernel/dev/serial.c`**

- 16550 UART driver on COM1 (port `0x3F8`), polled, no interrupts.
- Provides `serial_puts`, `serial_put_hex`, `serial_put_dec` and a tiny `serial_printf` supporting `%s %x %u %c %%`.
- Linked into both halves. It is the only output channel that survives `ExitBootServices`, so without it a black screen cannot be told apart from a kernel that was never reached.

### Bootloader

**`boot/main.c`**

- `efi_main`, the entry point the firmware calls.
- Disarms the five-minute watchdog, otherwise the machine resets mid-run.
- Locates the Graphics Output Protocol and normalises the pixel format to RGBX or BGRX.
- Reads the memory map, oversized by eight descriptors so the buffer can be reused without allocating again.
- Walks the configuration table for the ACPI RSDP, preferring 2.0 over 1.0.
- Opens `\kernel.elf` on the ESP through the volume it was loaded from.
- Calls `ExitBootServices`, refreshing the map key and retrying up to three times, then jumps to the kernel with `boot_info_t` in RDI.
- Also holds freestanding `memset` and `memcpy`, because the compiler may emit calls to them and there is no libc.

**`boot/elf.h` + `boot/elf.c`**

- ELF64 loader for the kernel image.
- Validates magic, class, endianness, `ET_EXEC` and `EM_X86_64` before trusting anything.
- Walks the program header table and filters on `p_type`, so `PT_GNU_STACK` is correctly skipped rather than treated as loadable.
- Allocates each `PT_LOAD` at its `p_paddr` with `AllocateAddress` and copies it in.
- Zeroes everything between `p_filesz` and `p_memsz`, which is the kernel's `.bss`.
- Reads in a loop, because the firmware is allowed to return a short read.

### Kernel

**`kernel/arch/x86_64/entry.asm`**

- `_start`, the first instruction the kernel runs.
- `cli`, because there is no IDT yet and any interrupt would triple-fault.
- `cld`, because System V requires the direction flag clear on entry to C.
- Builds throwaway boot page tables (2 MiB pages, first 4 GiB seen as identity, direct map and kernel window), loads CR3 and jumps to the higher half.
- Switches to a 16 KiB stack in `.bss`, since the firmware's stack sits in memory the kernel is free to reclaim.
- Zeroes RBP to terminate the frame chain for the debugger, then calls `kernel_main` with `boot_info_t` still in RDI.

**`kernel/link.ld`**

- Loads the kernel at physical `0x100000` (everything below 1 MiB is legacy or firmware territory) and links it at `0xFFFFFFFF80000000` above that.
- Places `.text.entry` first, in a low `.boot` region, so `_start` sits at exactly that address and "is RIP even in the kernel?" is one glance in GDB.
- Page-aligns every section and brackets it with symbols, because the VMM maps each with its own permissions.
- Keeps `.bss` inside the same `PT_LOAD` with `memsz > filesz`, which is the case `boot/elf.c` zero-fills.
- Discards `.comment`, `.note` and `.eh_frame`, none of which are needed at runtime.

**`kernel/main.c`**

- `kernel_main`. Brings up every layer in dependency order, each with a self-test.
- Checks the magic in `boot_info_t` and refuses to draw on a mismatch, turning a wrong pointer into a clean stop.
- After the self-tests (timed and logged): the IO APIC, the terminal, the input devices with interrupts closed, the serial writer, and the shell. Then the "main" task ends.
- POC 1's test pattern - three dark-to-bright bars, one per colour channel, and a one pixel white frame - is the shell's `pattern` now. It is diagnostic, not decorative: a swapped RGB/BGR order shows up as red and blue trading places, and confusing `stride` with `width` makes the frame run diagonally instead of square.

**`kernel/arch/x86_64/gdt.c`, `tss.c`, `idt.c`, `isr.asm`**

- Our own GDT and TSS (with an IST stack for the double fault), and an IDT with one generated stub per vector.
- `idt_register_handler()` is the single way the rest of the kernel claims a vector; registered handlers return through `iretq`, unclaimed ones dump registers and halt.

**`kernel/arch/x86_64/pic.c`, `lapic.c`, `kernel/acpi/acpi.c`**

- The 8259 PICs are remapped off the exception vectors and fully masked.
- ACPI: RSDP to XSDT to MADT, every table checksummed; CPUs, IO APICs and IRQ overrides recorded.
- The Local APIC is mapped uncached and enabled with the timer masked; a self-IPI proves delivery, handling, EOI and return.
- The APIC timer itself: count silently (for calibration), or raise a vector periodically.

**`kernel/dev/hpet.c`, `kernel/time/timer.c`**

- HPET: found through ACPI, used only as a ruler, because it is the one clock that states its own frequency.
- Calibrates the APIC timer and the TSC against it: five runs of 10 ms, the median wins.
- Runs the tick at 1000 Hz and records when each one really arrived. Also counts ticks that never arrived, by asking the APIC when the current one was due - and moves the tick count on by them, so sleeps keep real time on a host that drops interrupts.
- Without an HPET, calibrates against the PIT. Reads the RTC once, for the wall clock.

**`kernel/time/stats.c`**

- The measurements the shell shows: rt wake-up latency and period error, input latency, and the kernel's own delay bounds - the longest interrupts-off section (every `irq_save` is timed) and the longest handler (`interrupt_dispatch` times every one).

**`kernel/lib/histogram.c`**

- Records a measurement in constant time without allocating, so an interrupt handler can use it. Exact minimum and maximum, median and p99 within 3%.

**`kernel/sched/sched.c`, `sched_test.c`**

- Fixed-priority preemptive scheduler, 32 levels, round robin within a level. Picking the next task is one `bsr` and one list operation, however many tasks exist.
- A switch is `isr_common` returning through a different task's interrupt frame. Being preempted and yielding use the same path.
- Sleeping, periodic tasks with deadlines, and `sched_preempt_disable()`, which the PMM, VMM and heap use to stay consistent.
- Wait queues with timeouts, which an interrupt handler can wake; kill; and a snapshot of every task, with its stack's high-water mark, for `ps` and `top`.

**`kernel/arch/x86_64/ioapic.c`, `kernel/dev/ps2kbd.c`, `ps2mouse.c`, `serial_input.c`, `kernel/input/input.c`**

- The IO APIC routes the ISA lines, honouring the MADT's overrides. Keyboard and mouse share the 8042; COM1 is decoded from VT100 sequences into the same key codes. All of them feed one input queue.
- The mouse is absolute under QEMU and VMware, through the VMware backdoor, so the host's pointer is the guest's; a PS/2 IntelliMouse elsewhere.

**`kernel/dev/serial_tx.c`**

- Serial output goes into a 64 KiB ring that a writer task drains, so nothing waits for the wire; a fatal error drains it directly.

**`kernel/term/`, `kernel/shell/`**

- A VT-style terminal emulator on the framebuffer: UTF-8, 256 and 24-bit colour, three fonts, anti-aliased drawn glyphs, scrollback, themes, a mouse pointer and selection, a live status bar.
- nysh, the shell, with oh-my-zsh's comforts built in: prompt themes, syntax highlighting, autosuggestions, completion menus, pipes, `$( )` and `$(( ))`. Its commands drive and measure the kernel: `ps`, `top`, `bench`, `stats`, `clock`, `rt`, `spin`. See `project/README.md`.

**`kernel/fs/`, `kernel/dev/ahci.c`**

- A VFS with an operations table per filesystem, mounts and a sleeping recursive lock; a ramfs at `/`, filled from the ustar initrd the bootloader loads next to the kernel.
- An AHCI driver, one polled command slot per port, finds the disks; `persist.c` keeps `/home/root` on one that is blank or already its own, as A/B snapshots behind a checksummed superblock. The disk booted from is never written.

**`kernel/gfx/`, `kernel/gui/`**

- Integer-only drawing on premultiplied ARGB surfaces: anti-aliased rounded rectangles, gradients, blur, shadows, and a path rasterizer that draws icons and glyphs; a TrueType engine reads Inter from the filesystem.
- The `desktop` task composites the screen from damaged rectangles - wallpaper, windows, top bar, dock, popups, the pointer - and runs the window manager and the apps. The terminal draws into its window from the shell's task and reports damage; keys reach it through the shell's input queue, COM1 directly.

**`kernel/mm/pmm.c`, `vmm.c`, `heap.c`**

- PMM: a bitmap over the UEFI memory map, one bit per 4 KiB page. Boot-services memory is reclaimed once the kernel is on its own page tables.
- VMM: our own 4-level page tables. No identity map, a direct map of RAM at `0xFFFF800000000000` on 2 MiB pages, the kernel in the higher half with W^X per section, NX and WP on.
- Heap: `kmalloc`/`kfree` with size classes for small blocks and VMM-mapped pages (plus a guard page) for large ones.

**`kernel/lib/string.c`**

- `memset`/`memcpy`, which the compiler may emit calls to even when freestanding.

---

## Where the code is going

1. ~~GDT and a TSS descriptor, replacing the firmware's~~ done
2. ~~IDT, exception handlers, handler registration, PIC masked, MADT, Local APIC enabled~~ done
3. ~~physical memory manager, built on the memory map already in `boot_info_t`~~ done
4. ~~paging, our own page tables, higher-half kernel, heap~~ done
5. ~~Local APIC timer and its calibration against the HPET~~ done
6. ~~jitter measurement: histograms, min/median/p99/max, `make jitter`~~ done
7. ~~deterministic scheduler~~ done
8. ~~IO APIC, keyboard, mouse and serial input; a terminal and shell to drive and measure the kernel~~ done (POC 2)
9. ~~graphics layer: back buffer, drawing primitives, taking the framebuffer over from the terminal~~ done, as a desktop: compositor, windows, apps
10. ~~files~~ done: a VFS and ramfs from an initrd, and the home directory kept on disk
11. the reference game as a scheduled task

Steps 1 to 4 are features 2 and 3 of the research document, 5 and 7 are feature
4, 6 is feature 7 - shown live in the terminal's status bar, `top` and
`stats` - and 8 is feature 6, stage a.

Timing consistency, the metric the project is judged on, is measured on every
boot and judged by `make check`, which runs scripted sessions under
deterministic time, so the numbers are the kernel's alone. `make check-hw`
shows the same on the real CPU through a hypervisor, mostly the host's jitter.
A real machine is still to be measured.

`poc1/` is frozen. It is the evidence for the research document and stays
buildable on its own.
