# `project/` — structure notes

These notes cover every file in `project/`, what it does, and how the pieces fit
together. `project/` is POC 1's code re-laid-out as a real OS source tree: same
boot flow as `poc1/`, but `serial` moved into `kernel/dev/`, headers moved into
`include/`, and the entry stub moved under `kernel/arch/x86_64/`. `poc1/` is
frozen as the proof snapshot; `project/` is the tree that grows from here.

It has since grown POC 2: ACPI, the APICs, the calibrated clock, the
scheduler, input, and the terminal and shell. [`README.md`](README.md) covers
those, with the criteria and measurements; these notes cover the boot path and
the foundations under them, and map the rest.

## The one idea to hold on to

There are **two separate programs** in this directory, built by two different
compilers into two different formats, and they meet exactly once:

| | bootloader | kernel |
| --- | --- | --- |
| source | `boot/` | `kernel/` |
| format | PE32+ (`BOOTX64.EFI`) | ELF64 (`kernel.elf`) |
| ABI | Microsoft x64 (`ms_abi`) | System V (`sysv_abi`) |
| runs | under UEFI firmware | on bare metal, firmware gone |
| can call firmware? | yes, until `ExitBootServices` | no, never |

The handoff is a single call — `boot/main.c:366` jumps to the kernel entry with
one pointer in RDI. That pointer is a `boot_info_t`. **Everything** the kernel
will ever know about the machine has to be inside that struct, because after
`ExitBootServices` there is no firmware left to ask.

## Directory map

```
project/
├── Makefile                      both builds, the disk image, QEMU, the 10x test
├── include/                      headers shared across the two halves
│   ├── bootinfo.h                THE handoff contract (read this first)
│   ├── uefi.h                    vendored UEFI types/protocols we touch
│   └── kernel/                   kernel headers: serial.h (used by both
│                                 halves), gdt.h, tss.h, idt.h, pic.h,
│                                 lapic.h, acpi.h, pmm.h, vmm.h, heap.h,
│                                 memmap.h, cpu.h, string.h, hpet.h,
│                                 timer.h, histogram.h, sched.h, vfs.h,
│                                 disk.h, sysvol.h, version.h, gfx.h, ttf.h, gui.h,
│                                 net.h, pci.h, usb.h, i2c.h, hid.h, bootlog.h,
│                                 iommu.h, catch.h
├── boot/                         the UEFI application — runs first
│   ├── main.c                    efi_main, boot stages 0-5, the jump
│   ├── system.c                  the installed system: \system\boot.cfg, slots,
│   │                             their manifests checked, the tries counted
│   ├── menu.c                    the boot menu; other systems' loaders started
│   ├── sha256.c                  the hash the slots are checked with
│   ├── loader.h                  what those three share with main.c
│   ├── elf.c                     ELF64 parse + PT_LOAD placement
│   └── elf.h                     one function: elf_load_kernel()
└── kernel/                       the ELF kernel — runs after the jump
    ├── arch/x86_64/entry.asm     _start: boot page tables, jump to the higher
    │                             half, stack setup, call into C
    ├── arch/x86_64/gdt.c, tss.c  our own GDT and TSS (IST1 for #DF)
    ├── arch/x86_64/idt.c, isr.asm  256 stubs; faults dumped, interrupts dispatched
    │                             and timed; the IRQ path is also the context switch
    ├── arch/x86_64/catch.asm     fault_catch(): where a kernel task goes back to
    │                             after a CPU fault, instead of the machine halting
    ├── arch/x86_64/pic.c         8259s remapped to 32-47 and masked
    ├── arch/x86_64/lapic.c       Local APIC enable, EOI, self-IPI test
    ├── arch/x86_64/ioapic.c      IO APIC: ISA lines to vectors, MADT overrides
    ├── acpi/acpi.c               RSDP -> XSDT -> MADT, HPET
    ├── dev/hpet.c, pit.c, rtc.c  the ruler (or its fallback) and the wall clock
    ├── time/timer.c              calibration, the 1000 Hz tick, jitter statistics,
    │                             lost-tick catch-up, the clock API
    ├── time/stats.c              the shell's measurements, the kernel's delay bounds
    ├── sched/sched.c             fixed-priority preemptive scheduler
    ├── sched/sched_test.c        its self-test; also shows how to write a task
    ├── lib/histogram.c           constant-time recording, median / p99 / max
    ├── main.c                    kernel_main: bring-up order, self-tests, devices,
    │                             then the shell; main ends
    ├── mm/pmm.c                  physical memory manager (bitmap, 4 KiB pages)
    ├── mm/vmm.c                  our own 4-level page tables, direct map, W^X
    ├── mm/heap.c                 kmalloc/kfree: size classes + mapped pages
    ├── input/input.c             the queue the keyboards and the mouse feed
    ├── dev/ps2kbd.c, ps2mouse.c  the 8042's two ports; the media keys' 0xE0 codes
    ├── dev/xhci.c                USB: xHCI, HID keyboards (and their media keys),
    │                             mice and tablets (polled); class drivers' endpoints
    ├── dev/usbnet.c              USB network devices: CDC-ECM, CDC-NCM, RNDIS
    ├── dev/usbstore.c            USB storage: sticks as disks, so nyrf can run from one
    ├── dev/pci.c                 PCI: every function, found through the bridges; claims, names
    ├── dev/bootlog.c             the boot log: COM1 kept, written to ~/.log/boot-N.log
    ├── dev/iommu.c               VT-d turned off if the firmware left it on
    ├── dev/rtw89/                the Wi-Fi chip, Realtek's RTL8852BE: a port of
    │                             Linux's rtw89 (v6.12), the radio side of wifi.h
    │     main.c                  nyrf's: bring-up in Linux's order, the station's
    │                             calls, the poll task, wifihw
    │     mac.c, fw.c, pci.c      Realtek's: power, efuse, MAC; the firmware and its
    │                             commands; PCIe, rings (the rings' code is nyrf's)
    │     phy.c, rtw8852b.c       Realtek's: baseband, radio, power; the chip's own
    │     rfk.c                   Realtek's calibrations, unchanged
    │     cam.c, core.c           address tables; descriptors, PHY status, receive
    │     table.c, rfk_table.c,   made by tools/rtw89gen.py from Linux's sources
    │     reg.h
    │     core.h, defs.h,         the state, cut down; Linux's definitions; its
    │     inline.h, compat.h/.c   inline helpers; Linux's vocabulary, and its runtime
    ├── dev/i2c_dw.c              Intel LPSS DesignWare I2C masters (polled)
    ├── dev/i2c_hid.c             HID over I2C: the touchpad, found through ACPI's bytes
    ├── dev/hid.c, touchpad.c     HID report descriptors; a precision touchpad's frames,
    │                             as a Mac's gestures: taps, drags, clicks, scrolling
    ├── dev/backlight.c           the screen's backlight: Intel's display PWM
    ├── dev/serial.c              16550 UART driver (compiled into BOTH halves)
    ├── dev/serial_tx.c, serial_input.c   COM1 output ring; COM1 as a keyboard
    ├── term/                     the terminal emulator, glyphs, themes, fonts
    ├── shell/                    nysh: editor, prompts, plugins, commands
    ├── fs/vfs.c, ramfs.c, tar.c  the VFS, the RAM filesystem at /, the initrd
    ├── fs/fat32.c                FAT32 with long names, on partitions or whole
    │                             disks, any number of volumes
    ├── fs/persist.c              the home directory: nyrf-home, or (in
    │                             development) a FAT32 disk, on /home/root
    ├── fs/sysvol.c               nyrf-system on /system; boot.cfg; manifests;
    │                             an update's try confirmed
    ├── dev/ahci.c                PCI configuration space; SATA disks (polled);
    │                             disk_write(), where the write rule is checked
    ├── dev/nvme.c                NVMe drives, as disks
    ├── dev/part.c                GPT (and MBR) read and checked; partitions as
    │                             block devices; which sectors may be written
    ├── version.c                 the version, from make VERSION=
    ├── proc/proc.c               processes: ELF, address spaces, ring 3, system calls
    ├── arch/x86_64/smp.c         the other CPUs started (ap_boot.asm: their trampoline)
    ├── net/e1000.c               a network card: Intel e1000 / e1000e, polled
    ├── net/rtl8168.c             a network card: Realtek RTL8111/8168, polled
    ├── net/net.c                 Ethernet, ARP, IPv4, ICMP, UDP, DHCP, DNS, SNTP;
    │                             which card is used (a cable before Wi-Fi)
    ├── net/wifi/                 the 802.11 station, the station side of wifi.h:
    │     station.c               its task: scan, join, beacon loss, rejoin; the API
    │                             the shell and desktop call; ~/.config/wifi
    │     frames.c                beacons read (security, and why not), requests written
    │     eapol.c                 the supplicant: four-way and group key handshakes
    │     data.c                  data frames <-> Ethernet, CCMP, the "wifi" nic_t
    │     wpa_crypto.c            PSK, PRF, MIC, key wrap, CCM/CCMP; the test vectors
    │     hwsim.c                 the tests' radio: QEMU's RTL8139 wired to
    │                             tools/wifi_ap_sim.py
    ├── net/tcp.c                 TCP: connections out and in, retransmission, windows
    ├── net/httpd.c               serve: a folder shared over HTTP, uploads too
    ├── net/ssh.c                 ssh: SSH 2, curve25519, aes128-ctr, known_hosts, a pty
    ├── net/http.c, tls.c         HTTP/1.1 and URLs; TLS 1.3, the client
    ├── net/x509.c                certificates: chains, names, signatures
    ├── gfx/gfx.c, raster.c       surfaces, fills, rounded rects, blur, shadows;
    │                             the path rasterizer
    ├── gfx/ttf.c                 TrueType: outlines, kerning, a glyph cache
    ├── gfx/png.c                 PNG: every colour type and depth, Adam7; encoding
    ├── gfx/jpeg.c                JPEG: baseline and progressive
    ├── gfx/image.c               pictures by their bytes; ICO
    ├── gfx/gif.c                 GIF: the first frame, interlaced or not
    ├── gfx/webp.c, webp_tables.h WebP: lossless (VP8L) and lossy (VP8), alpha;
    │                             the RFC 6386 tables
    ├── gfx/svg.c                 SVG: paths, arcs, shapes, strokes, transforms, <use>
    ├── web/html.c                HTML: tokenizer, tree building, entities
    ├── web/css.c                 CSS: selectors, cascade, var(), calc(), @media
    ├── web/layout.c              boxes, lines, floats, positioning, flex, grid,
    │                             tables, images, fields
    ├── web/fetch.c               a page's requests: redirects, cache, file: and data:
    ├── web/cookie.c              the cookie jar: RFC 6265, kept in ~/.config/web
    ├── web/script.c, script.h    pages' scripts: their task, the page lock, input and
    │                             request rings, fetch tasks, the console (no SSE)
    ├── web/dom.c                 the DOM for scripts, selectors, the script task's
    │                             event loop (built with SSE)
    ├── js/                       the JavaScript engine (built with SSE): js_parse.c,
    │                             js_compile.c, js_vm.c, js_obj.c, js_rt.c (heap,
    │                             collector), js_regexp.c, js_num.c, js_lib_*.c
    ├── gui/gui.c                 the compositor: damage, layers, the desktop task
    ├── gui/wm.c                  windows: focus, frames, drag, resize, snap, animation
    ├── gui/desktop.c             wallpapers, the top bar, the dock, toasts
    ├── gui/osd.c                 the volume and brightness overlay; the media keys
    ├── gui/wifi_menu.c           the top bar's Wi-Fi icon and menu, the password
    │                             dialog; the pieces Settings' Wi-Fi page draws too
    ├── gui/launcher.c, icons.c, widgets.c   search; icons; shared widgets
    ├── gui/switcher.c            Alt+Tab: every window as it looks, to pick from
    ├── gui/app_web.c             Web: the browser - tabs, forms, selection, menus
    ├── gui/web_pages.c           Web's own pages: start, history, cookies, source, errors
    ├── gui/web_store.c           Web's history, bookmarks, zoom, certificates, downloads
    ├── gui/app_claude.c          Claude: chats over the API, streamed, kept per chat
    ├── gui/connect.c             Connect your Anthropic account: paste, the USB stick, the Console
    ├── gui/app_store.c           the Store: packages and built-in apps, install, update, remove
    ├── gui/app_spotify.c         Spotify: a Spotify Connect remote over the Web API
    ├── gui/markdown.c            Markdown laid out into runs and boxes, drawn, hit-tested
    ├── gui/field.c               text fields, one line or several, wrapped
    ├── gui/app_*.c               Terminal, Files, Text, Viewer, Monitor,
    │                             Settings, Calculator, About, Comet
    ├── gui/app_code.c            Code: the window - the spine, drawers, chips,
    │                             groups, status line, keys, state, dialogs
    ├── gui/code/                 Code's parts, sharing code.h:
    │     buf.c                   gap buffer, documents, undo, saving, folds
    │     lang.c, regex.c         tokenizers for 13 languages; a backtracking regex
    │     view.c                  the editor: cursors, edits, keys, mouse, drawing
    │     find.c, palette.c       the find shelf; the palette and Quick Open
    │     side.c, panel.c         the drawer: Files, Find, Outline, Run; the
    │                             console: terminals, Problems, Output, References
    │     diag.c, intel.c         problems from cc; C index, completion,
    │                             signatures, hovers, definitions, rename
    │     ai.c, chat.c            Claude: suggestions, inline edits, the conversation
    │     settings.c, ui.c        settings and their page; themes, fields
    │     glyph.c                 Code's glyphs: line symbols, rounded, and dots
    ├── gui/apps.c                every app, in one list: the launcher's and open's
    ├── gui/userwin.c             programs' windows: their pixels, events, text, sound
    ├── gui/entries.c             .app entries: programs the desktop can start
    ├── net/claude.c              Claude over the Messages API, streamed
    ├── lib/string.c, fmt.c       mem*/str* and a freestanding vsnprintf
    ├── lib/zlib.c                inflate (raw, zlib, gzip), deflate, CRC-32, Adler-32
    ├── lib/crypto.c              SHA-2, HMAC, HKDF, X25519, ChaCha20-Poly1305, AES-GCM;
    │                             SHA-1 and AES a block at a time, for Wi-Fi
    ├── lib/pkg.c                 packages: indexes, download, SHA-256, unpack into ~/.local, records
    ├── shell/cmd_pkg.c           pkg: update, search, info, install, remove, upgrade, list, source
    ├── shell/cmd_wifi.c          wifi: scan, join, leave, on, off, known, forget
    └── link.ld                   loaded at 0x100000, linked at
                                  0xFFFFFFFF80100000; section layout
tools/                            check.py (the make check harness), drive.py (a
                                  scripted session: commands, keys, pointer,
                                  screenshots), mock_claude.py, mock_spotify.py,
                                  spotify-login.py (signs nyrf in to Spotify, once),
                                  mkpkg.py and pkgicons.py (make packages), bdf2c.py,
                                  homefs.py (reads home.img), nyrfimg.py (GPT and
                                  FAT32 images, the USB image, manifests),
                                  installtest.py and fakeboot.c (make check-install),
                                  the installers: install-windows.ps1,
                                  uninstall-windows.ps1, install-linux.sh;
                                  wifi_ap_sim.py (access points and a LAN on a
                                  simulated air) and wifitest.py (make check-wifi);
                                  test/: host tests of the RTL8168 and RTL8852BE
                                  drivers (simulated chips), the HID parser and gestures, the ACPI
                                  search for I2C devices, and WPA2's cryptography
                                  against its test vectors; webtest/: pages that prove
                                  scripts run in Web; sse_check.py: only script.c
                                  enters SSE code
tools/pixfont2c.py                pixel TrueType fonts into bitmaps (Last Ember's Tiny5 and Jersey 15)
tools/rtw89gen.py                 the RTL8852BE's tables and registers from Linux's rtw89
                                  sources: table.c, rfk_table.c, reg.h (--check compares)
tools/rtw89diff.py                each ported function of the RTL8852BE driver against
                                  Linux's of the same name: identical, changed, or nyrf's
tools/host/                       nyrf.h for building cc and its tools on Linux; nyrfemu.c, which
                                  runs nyrf's programs there (int 0x80 trapped by seccomp)
packages/                         a directory a package: PKG, src/, files/, icon.png (make packages)
rootfs/                           the initrd: /etc/nyshrc, /home/root, the fonts;
                                  /usr/share/web/dom.js (the browser's objects for
                                  scripts), /usr/share/js-tests (js -t);
                                  usr/lib/python/ (Python's modules written in Python),
                                  usr/share/py-tests/ and lua-tests/ (run.py, run.lua and
                                  test files with the reference's .out), usr/src/py/ and
                                  usr/src/lua/ (sample programs)
rootfs/usr/include/, usr/lib/nyrf/ the headers and C library cc builds programs with
rootfs/lib/firmware/rtw89/        the RTL8852BE's firmware from linux-firmware, its licence beside it
rootfs/usr/src/                   sources cc builds on nyrf: tests/ (cc's suite and its runner),
                                  make-demo/, hello.asm; /bin's own are copied in at build time
userland/                         user programs: lib/ (crt0, libc, math, gui, readline), bin/ (into /bin;
                                  bin/js.c is the js command, on kernel/js/'s files),
                                  apps/<name>/ (a program of several files), include/gui.h (windows)
userland/bin/cc.c, cc/            cc: lex, pp, type, parse, init, gen, object, link, util
userland/bin/c.c, make.c, as.c    the C shell (cc's passes linked in), make, the assembler
userland/lang/                    what both interpreters stand on: plat (files, time, keys,
                                  setjmp, stack switching; nyrf or POSIX), gc (mark and
                                  sweep, conservative over the C stack), dtoa (exact float
                                  <-> text), dmath (exp, log, pow, trig in double-double)
userland/python/                  python: parser (tokens, INDENT/DEDENT, f-strings, tree),
                                  compile (scopes, bytecode), vm (frames, calls,
                                  generators, exceptions), object (types, attributes,
                                  classes, descriptors), num, str, list, dict, exc,
                                  builtins, modules (sys, os, math, time, random, nyrf),
                                  json, import, match, main (the command and its prompt)
userland/lua/                     lua: lex, parse (tree, names resolved), code (bytecode),
                                  vm (calls, metamethods, errors, coroutines), object
                                  (strings, tables, GC hooks), lib* (base, string, table,
                                  math, io, os, utf8, nyrf), main (the command and prompt)
userland/apps/outbound/           Outbound, the driving game, and its software renderer:
    ├── ob.h                      the shared state (G) and every file's functions
    ├── main.c                    the window, the keys, the frame; --bench, --shot, --icon
    ├── road.c                    the road's heading function, lanes, the terrain rings, probe()
    ├── chunk.c, world.h          180 m chunks streamed in stages; road, paint, barrier, ground
    ├── scenery.c                 hedges, gorse, stone, trees, villages, the church, the city
    ├── render3d.c, r3d.h         meshes, the camera, clipping, the scanline fill, 1/z depth, fog
    ├── mesh.c, mesh.h            primitives lit as they are made (boxes, cones, polyhedra)
    ├── facade.c                  windows and roof tiles as palettised pictures
    ├── sky.c, post.c             the sky dome on a coarse grid; vignette, scaling into the window
    ├── weather.c                 the four conditions, three.js's lighting and ACES, the road's
    │                             sheen, metal and paint, rain and snow
    ├── car.h, carspec.c, car.c   the eight cars' specs; their meshes, lit each frame; traffic's
    ├── physics.c, drivetrain.c   the car and the engine, clutch and gearbox, as the original's
    ├── traffic.c, autopilot.c    the other cars; the autopilot
    ├── camera.c                  chase, high and wide, bonnet, the showroom
    ├── engine_sound.c            the Web Audio graph, synthesised: saws, noise, biquads
    ├── hud.c, menu.c, text.c     the cluster and the route; the picker; the kernel's text
    ├── png.c                     a PNG writer (the icon, screenshots)
    └── host/                     the same sources built on the development machine
userland/apps/lastember/          Last Ember, the survival game (/bin/lastember): game.c the
                                  simulation, world.c the island, data.c the balance tables,
                                  render.c and sprites.c the drawing, canvas.c a small Canvas 2D,
                                  pixel.c the pixel-art compositor, ui.c the HUD and menus,
                                  audio.c the synthesiser, font.c the pixel fonts, main.c the
                                  window, input and loop
```

## Read them in this order

1. `include/bootinfo.h` — 56 lines, the contract. Nothing else makes sense first.
2. `boot/main.c` — the boot sequence, top to bottom, in order.
3. `kernel/arch/x86_64/entry.asm` → `kernel/main.c` — the other side of the jump.
4. `Makefile` — why there are two of everything.

Leave `include/uefi.h` for last: it is 313 lines of transcribed spec, reference
material rather than logic.

---

## `include/bootinfo.h` — the handoff contract

A packed struct, 72 bytes, carrying:

- **framebuffer**: `fb_base`, `fb_size`, `width`, `height`, `stride`,
  `pixel_format`
- **memory map**: `mmap_ptr`, `mmap_size`, `desc_size` — what the physical
  memory manager is built from
- **ACPI**: `rsdp` — where `kernel/acpi/` starts looking for the APICs and
  the HPET
- **`magic`** = `"NYRFOS01"`. The kernel refuses to draw if it does not match,
  so a wrong pointer becomes a clean stop instead of garbage on screen.
- **where it came from**: `boot_slot`, `boot_flags`, `system_guid`,
  `loader_version` - which slot of an installed system, whether as an
  update's one try, from which partition - behind a `boot_magic` of their
  own. An update replaces the kernel and not the loader, so the two can be a
  version apart: a kernel started by a loader from before these fields finds
  no `boot_magic` and takes itself for the development layout.

Two details worth internalising, because they are the reason this file is the
important one:

- **Compiled twice, two ABIs.** Only the *layout* has to agree, which is why
  every field is fixed-width and the struct is packed.
- **`_Static_assert` on `sizeof` and four offsets.** These fire in *both*
  compilations, so a future edit that moves a field breaks the build instead of
  producing a garbled screen. If you add a field, add it at the end and update
  the assertions deliberately.

`stride` vs `width` is the trap: `stride` (`PixelsPerScanLine`) includes
padding, `width` does not. Row arithmetic always uses `stride`.

## `boot/main.c` — the UEFI application

`efi_main` is the firmware's entry point; everything above it is support. The
sequence:

| stage | what | where |
| --- | --- | --- |
| 0 | disarm the 5-minute watchdog, `serial_init` | `efi_main` |
| 1 | the installed system and its slot, or the menu; or `\kernel.elf` beside the loader | `system_find`, `pick_slot`, `menu_run` |
| 2 | `locate_gop` + normalise the pixel format | `choose_display` |
| 3 | `get_memory_map`, report totals | `report_memory_map` |
| 4 | `find_rsdp` from the configuration table | `find_rsdp` |
| 5 | load the kernel's segments | `elf_load_kernel` |
| — | allocate + fill `boot_info_t` in its own page | `efi_main` |
| 6 | refresh map → `ExitBootServices` (retry ×3) | `efi_main` |
| 7 | jump to the kernel, never return | `efi_main` |

Stage 1 is the only one that differs between the two layouts. In
development no volume has `\system\boot.cfg`, and the kernel and the initrd
are `\kernel.elf` and `\initrd.tar` beside the loader, with no menu and no
wait. Installed, `boot/system.c` finds the system partition and checks the
slot `boot.cfg` names against its manifest - SHA-256 of both files, before
anything of the kernel is placed - and `boot/menu.c` gives a few seconds in
which a key opens the menu. `pick_slot` in `main.c` is the A/B policy: an
exhausted try is marked failed and the default boots; a try with tries left
is counted down in `boot.cfg` before it boots, or not tried if that write
fails; a slot that fails its check is skipped for the other, with
`NYRF_BOOT_FALLBACK` set for the kernel. A verified kernel that still will
not load, on a try, resets the machine, whose next boot then goes back.

Non-obvious points, all of them deliberate:

- **`memset`/`memcpy` are defined locally** (32-49). GCC lowers struct
  assignment into calls to these even under `-ffreestanding`, and there is no
  libc to link.
- **The memory-map buffer is oversized by 8 descriptors** (160). `AllocatePool`
  itself changes the map, so asking for the exact size is a race with yourself.
  The buffer is allocated once and reused.
- **`ExitBootServices` runs in a refresh-and-retry loop** (337-354). The map key
  goes stale whenever anything allocates. This loop is *required*, not
  defensive — and the `make check` comment names it as the first suspect if a
  run ever fails.
- **Descriptors are walked with `desc_size` stride, not `sizeof`** (180-181).
  The firmware is allowed to make descriptors bigger than the struct.
- **`fatal()`** logs to serial *and* ConOut, then halts forever. A corrupt
  `kernel.elf` is supposed to land here — that is the POC's recovery test.
- **After `ExitBootServices`, `ST` and `BS` are nulled** (362-363) so any
  accidental later use faults loudly instead of working by luck.
- The kernel-entry typedef is explicitly `__attribute__((sysv_abi))` (23) —
  that is what puts `boot_info` in RDI across the ABI boundary.

## `boot/elf.c` — the loader

Self-contained ELF64 reader; local `elf64_ehdr_t` / `elf64_phdr_t`, no
`elf.h` from a toolchain.

- `read_at` loops, because the firmware is allowed to return a short read (47).
- `header_is_valid` checks magic, 64-bit LE, `ET_EXEC`, `EM_X86_64`, and a sane
  program-header table — each with its own log line, so a rejection tells you
  *why*.
- **`ET_EXEC` is required**, not `ET_DYN`: the kernel must be fixed-address.
- For each `PT_LOAD`: `AllocatePages(AllocateAddress, …)` at **`p_paddr`** —
  honoured rather than `p_vaddr`, because the firmware still has everything
  identity-mapped (138-146).
- The gap between `p_filesz` and `p_memsz` is `.bss` and is **zeroed by the
  loader** (162-166). `link.ld` deliberately keeps `.bss` in the same segment so
  this path is the one that runs.
- Returns `e_entry` through `*entry`.

## `kernel/arch/x86_64/entry.asm` — `_start`

`_start` runs at physical `0x100000` on the firmware's identity map, but the
rest of the kernel is linked at `0xFFFFFFFF80100000`. So before anything else
it builds throwaway boot page tables in `.boot.bss` (2 MiB pages over the
first 4 GiB, visible three ways: identity, direct map at
`0xFFFF800000000000`, and the kernel window at `0xFFFFFFFF80000000`), loads
CR3, and jumps to the high half with an absolute `mov rax, …; jmp rax`. There
it points RSP at its own 16 KiB `.bss` stack and calls `kernel_main` with RDI
(the physical `boot_info_t*`) untouched. `vmm_init()` replaces these tables a
few milliseconds later.

Its own section `.text.entry` exists so `link.ld` can place it **first** —
`_start` then sits at exactly `0x100000`, making "is RIP even in the kernel?" a
single glance in GDB.

Why a separate stack at all: the firmware stack lives in memory the kernel is
free to reclaim.

## `kernel/main.c` — the boot sequence

`serial_init`, verify magic, then everything in dependency order: GDT, TSS
and IDT; the PMM, the VMM (own page tables, switch to them), the heap; ACPI,
boot memory reclaim, PIC masking, the Local APIC; the HPET (or the PIT) and
the tick, which is where interrupts are enabled; the scheduler. Each of those
runs a self-test on every boot, and their time is logged. Then the IO APIC,
the terminal on the framebuffer, the keyboard, mouse and serial input - set up
with interrupts closed, see the comment there - the serial writer, and the
shell task; `kernel_main`, the task "main" since `sched_init()`, then ends.
The README's "Flow" section has the sequence with what each step does.

Drivers for hardware QEMU does not have (the RTL8168, the LPSS I2C
touchpad, Smart Sound) are brought up by tasks after boot, never by
waiting in this function, and log every step; `bootlog_init()` keeps
everything sent to COM1 from the first line, and `bootlog_start()`, once
the home is mounted, writes it to `~/.log/boot-N.log`.
`NYRF_TEST_IOMMU` turns VT-d on with an empty table before `iommu_init()`
turns it off, to test that path under QEMU's intel-iommu.

`NYRF_TEST_FAULT=1..6` (via `KERNEL_CFLAGS_EXTRA`) provokes, in turn: #DE,
#PF on an unmapped address, #PF writing into `.text`, #PF executing from
`.bss` (NX), #PF on a null read, and #DF from a task that overflows its stack.
3 to 5 prove the page tables enforce what they claim; 6 proves the page below a
task's stack is unmapped and that IST1 does its job.

POC 1's graded test pattern lives on as the shell's `pattern`
(`term_test_pattern()` in `kernel/term/terminal.c`), which draws it over the
whole screen until a key. `pack()` there handles both byte orders.

## `kernel/mm/pmm.c` — physical memory manager

A bitmap, one bit per 4 KiB page, 1 = used, built from the UEFI memory map in
`boot_info_t`. 16 KiB of bitmap covers 512 MiB.

- **Sized by RAM, not by the map.** The map on QEMU runs to 13 GiB because of
  PCI windows; the bitmap covers only up to the highest conventional /
  boot-services / loader-code page.
- **Starts all-used, carves out free.** Only `EfiConventionalMemory` is marked
  free at first. Boot-services memory and the bootloader's code are covered
  but stay reserved until `pmm_reclaim_boot_memory()`, which runs after the
  kernel is on its own page tables and has read ACPI (about 44 MiB on QEMU).
- **Always reserved:** the first MiB (so page 0 is never handed out, `0` can
  mean "out of memory", and an SMP trampoline has somewhere to go later), the
  kernel image (`__kernel_start`..`__kernel_end` from `link.ld`), and the
  bitmap's own pages.
- **Allocation is next-fit over 64-bit words**, skipping full words in one
  compare and finding a free bit with `ctz`. Still a scan, so its cost depends
  on memory state — acceptable while nothing timing-critical allocates, and
  the thing to replace (free list / pools on top of the bitmap) when something
  does.
- **`pmm_free_page` halts** on an unaligned address, an address outside tracked
  memory, or a double free.
- `pmm_self_test` runs on every boot (allocate 3, write/read a tag, free,
  check the count), so `make check` covers the allocator too.

It hands out physical addresses; they are touched through the direct map
(`phys_to_virt()`), never used as pointers directly.

## `kernel/mm/vmm.c` — our own page tables

Four levels (PML4 → PDPT → PD → PT), every table a zeroed PMM page reached
through the direct map. The address space it builds:

| range | what | pages |
| --- | --- | --- |
| `0` … | nothing — no identity map survives, so null faults | — |
| `0xFFFF800000000000 + phys` | direct map of all RAM in the memory map, RW, NX | 2 MiB where aligned |
| `0xFFFF800000000000 + phys` | framebuffer, RW, NX | 2 MiB |
| same, on demand | MMIO (LAPIC) via `vmm_map_phys()`, uncached | 4 KiB |
| `0xFFFFC00000000000` … | large `kmalloc` blocks + guard pages | 4 KiB |
| `0xFFFFFFFF80000000 + phys` | kernel: `.text` RX, `.rodata` R, `.data/.bss` RW NX | 4 KiB |

- **W^X is enforced**: `vmm_map_page` halts on a writable+executable request,
  and the kernel image is cut out of the direct map so `.text` has no writable
  alias.
- **NX and WP are switched on** (EFER.NXE, CR0.WP) before CR3 is loaded; WP is
  what makes ring 0 obey read-only pages at all.
- **2 MiB pages** for the direct map and framebuffer — the answer to open
  question 1.6: one TLB entry per 2 MiB instead of 512. Adjacent RAM
  descriptors are merged first so seams do not force 4 KiB pages. The kernel
  stays on 4 KiB pages because its sections need different permissions.
- **Huge pages are split on demand** when a 4 KiB mapping lands inside one.
- **The switch is safe** because the code doing it (high `.text`) and its stack
  are mapped at the same address in the boot tables and ours. CR4.PGE is
  toggled afterwards to flush any global entries the firmware left.
- `vmm_translate` returns 0 for "unmapped"; that is unambiguous because
  physical page 0 is mapped nowhere.

## `kernel/mm/heap.c` — kmalloc / kfree

Seven size classes (32 … 2048 bytes, 16-byte header included), each a LIFO
free list plus a bump pointer into its current PMM page: O(1) except when a
class needs a new page. Larger requests take whole pages, mapped contiguously
at `VMM_HEAP_BASE` with an unmapped guard page after each block. A magic word
in the header catches double frees and foreign pointers.

## `kernel/arch/x86_64/idt.c`, `isr.asm` — interrupts

`isr.asm` generates one stub for each of the 256 vectors (error-code vectors:
8, 10-14, 17, 21, 29, 30) and exports `isr_stub_table`. Every stub reaches
`interrupt_dispatch()`, which calls the handler registered for that vector
with `idt_register_handler()` and then returns through `iretq`; an unclaimed
vector dumps registers and halts as before - unless the task that faulted
armed a catch point (`catch.h`, `catch.asm`, `fault_catch_arm()`): then, if
the fault came with interrupts on and preemption on (no section of the
kernel's left halfway), the frame is turned back to that point, as
longjmp would, and the fault is a line in the log. A web page's script
task (`dom.c`) arms one, so a bug the engine hits on some page stops
that page's scripts instead of the machine.

`interrupt_dispatch()` returns the frame to resume, and `isr_common` loads it
into RSP before popping. Normally it is the frame that came in. When the
scheduler picks another task it is that task's frame, and that one `mov` is the
context switch.

## `kernel/arch/x86_64/pic.c`, `lapic.c`, `kernel/acpi/acpi.c`

- **PIC**: remapped to vectors 32-47 (their power-on vectors overlap the
  exceptions), then every line masked via ports 0x21/0xA1. IRQ 7 / 15
  spurious interrupts are recognised through the ISR and dropped.
- **ACPI**: RSDP (checksummed) → XSDT (or RSDT on ACPI 1.0) → MADT, every
  table checksummed. The MADT's CPUs, IO APICs and IRQ overrides are copied
  into `acpi_madt`; `acpi_find_table()` finds the others, like the HPET.
- **Local APIC**: base from MSR 0x1B (cross-checked against the MADT), mapped
  uncached, enabled through the spurious vector register (0xFF), timer and
  LINT0 masked, error vector 0xFE. `lapic_self_test()` sends itself an IPI on
  vector 0xF0 and checks it was delivered once, handled, EOI'd and returned
  from — the whole interrupt path, end to end, without any device.

## `kernel/dev/hpet.c`, `kernel/time/timer.c` — the tick

Three clocks, each for what it is good at: the **HPET** states its own
frequency but is slow to read, the **Local APIC timer** raises the interrupt
from inside the core, the **TSC** is what every measurement reads.

- **Calibration**: the APIC timer and the TSC are counted over 10 ms of HPET
  time, five times, and the median is used. One disturbed run cannot spoil it.
- **The tick**: 1000 Hz, vector 0xE0, divisor 1 for the best resolution.
- **Statistics**: each tick records the interval since the last one, its
  distance from 1 ms (the jitter) and the handler's own length, in TSC cycles.
  They are converted only when printed, so there is no division in the handler.
- **Lost ticks**: the APIC holds one pending interrupt per vector, so two ticks
  due while interrupts are closed arrive as one. The handler reads how far the
  timer is into its current period, which gives the time the tick was *due*;
  due times are whole periods apart, so a gap is exact. Looking at intervals
  instead was tried first and undercounts: a handler that is always 0.4 periods
  late sees ordinary intervals and still loses ticks.
- **No HPET is fatal**: there is no second way to calibrate.

## `kernel/lib/histogram.c`

32 buckets per power of two, so a bucket is at most 1/32 of the value in it,
from one cycle up to 2^64. Recording is one increment plus exact min and max.

## `kernel/sched/sched.c` — the scheduler

Highest priority runs, equal priorities take turns of one tick.

- **O(1) choice**: a queue per priority and a 32-bit mask of non-empty ones;
  `bsr` finds the highest. The self-test compares a switch with 2 and with 32
  tasks ready and fails if the second costs twice as much.
- **New tasks** start from a hand-built `interrupt_frame_t`, as if interrupted
  just before their first instruction.
- **Sleeping** uses 256 slots indexed by wake tick, so a tick only looks at
  tasks that may be due.
- **Periods**: `sched_set_period()` / `sched_wait_period()`. The end of a period
  is its deadline; a late task is told how many it missed and continues at the
  next boundary, keeping the phase.
- **Stacks** are 16 KiB `kmalloc` blocks, so the page below is always unmapped.
  `idle` frees the stacks of tasks that ended, since none can free its own.
- **Locking**: queues are protected with `cli`, and the longest such section is
  measured and printed. The PMM, VMM and heap use `sched_preempt_disable()`
  instead, which holds back the switch but not the tick. Neither is enough for
  a second core.
- **Not there yet**: mutexes or any other way for tasks to wait for each other,
  per-task address spaces (they come with ring 3), and cutting off a task that
  overruns - an overrun is only reported. `serial_printf` from two tasks at once
  will mix their lines.

## `kernel/dev/serial.c` — 16550 UART on COM1

Polled, `outb`/`inb` inline asm. `serial_init` sets divisor 1 (115200 baud),
8N1, FIFOs on. Plus `serial_putc/puts/put_hex/put_dec` and a tiny
`serial_printf` supporting `%s %x %u %c %%`.

In the kernel, once the scheduler runs, output goes through a sink instead:
`kernel/dev/serial_tx.c` queues it in a ring that a writer task drains, so
nothing waits for the wire (each byte is a VM exit under a hypervisor), and
`serial_panic()` drains it directly on a fatal path. Receiving is
`kernel/dev/serial_input.c`: COM1 on IRQ 4, VT100 sequences decoded into
key codes, a second keyboard.

**This file is compiled into both halves** — twice, two ABIs, two object
suffixes (`.efi.o` and `.k.o`). It is the only output channel that survives
`ExitBootServices`, so without it a black screen is indistinguishable from a
kernel that was never reached. Note `%x` and `%u` take `uint64_t`, hence all the
explicit casts at the call sites.

## `kernel/link.ld`

`ENTRY(_start)`, load address `KERNEL_PHYS_BASE = 0x100000` (1 MiB — everything
below is legacy/firmware territory). Two regions: a low `.boot` + `.boot.bss`
(VMA = LMA) for `_start` and the boot tables, then `.text`, `.rodata`, `.data`,
`.bss` linked at `KERNEL_VMA_OFFSET = 0xFFFFFFFF80000000` above their load
address via `AT()`. Every section is page aligned and bracketed by
`__*_start/_end` symbols, because `vmm.c` maps each with its own permissions.
`__kernel_phys_start/_end` give the PMM the physical extent. The bootloader
needed no change: it already loads by `p_paddr` and jumps to `e_entry`.
`/DISCARD/` drops `.comment`, `.note*`, `.eh_frame*` — nothing needed at
runtime, and it keeps the `PT_LOAD` list short enough to read at a glance in
the log.

## `Makefile`

Targets: `all`, `run`, `run-fat`, `debug`, `check`, `check-hw`, `check-boot`,
`check-fat`, `jitter`, `dist`, `dist-files`, `check-install`, `clean`.

- **`VERSION`** (`make VERSION=v0.1.0`, by default `git describe`) is passed
  to two objects only, `kernel/version.k.o` and `boot/system.efi.o`, and
  `build/version.txt` changes only when it does, so a new version rebuilds
  two files.
- **`make dist`** fills `dist/` for a release: `kernel.elf`, `initrd.tar`,
  `nyrfboot.efi`, `manifest.txt` (sizes and SHA-256s, and `RELEASE_BASE` as
  its `base` line), `nyrf-usb.img` and the installers. `dist-files` is the
  same without the image. `tools/nyrfimg.py` makes the image and the
  manifest with Python alone.
- **`make check-install`** builds three versions in `build/itest/` - the
  third with `NYRF_TEST_FAULT=1` - and runs `tools/installtest.py` on them:
  the installed layout end to end, in QEMU.

Two toolchain paths per half, selected by `TOOLCHAIN=gcc|clang|zig`:

- **`zig` is the one that works on Windows.** mingw binutils cannot emit ELF at
  all, and MSYS2's LLD is built COFF-only — so neither can link `kernel.elf`.
  Zig bundles an LLD with the ELF backend. (This is why the recent commits are
  about adding a zig toolchain.)
- Flags that matter: `-mcmodel=kernel` (the kernel lives in the top 2 GiB),
  `-mno-red-zone` (an interrupt would silently corrupt it),
  `-fshort-wchar` for the EFI side (UEFI wants 16-bit `L""`), and
  `-mgeneral-regs-only` for the kernel — no SSE is ever enabled, so a
  vectorised drawing loop would fault on the first `xmm`.
- Sources are **globbed**, so a new `.c`/`.asm` anywhere in the tree needs no
  Makefile edit. `kernel/dev/serial.c` is the one file listed explicitly, in
  `BOOT_SRC`, because both halves need it.
- Image build uses `parted` + `mtools` to make a GPT disk with a FAT32 ESP
  **without root**. `run-fat` skips both tools by letting QEMU present
  `build/esp` as a FAT volume.
- `OVMF_CODE`/`OVMF_VARS` are probed across 7 known distro paths.
- `ESP_QEMU` runs the path through `cygpath -ws`: QEMU on Windows silently
  presents an *empty* volume for a vvfat path containing non-ASCII characters,
  and the firmware then drops to the UEFI shell. The 8.3 short form is always
  ASCII.
- **`make check` is the consistency test**: ten headless sessions driven by
  `tools/check.py` under `-icount`, deterministic time, each judged against
  every criterion in the README; 10/10 required. `make check-hw` runs the same
  session on the real CPU through WHPX or KVM. `make check-boot` is the plain
  boot test: ten boots, each to the shell's "ready" line; a single failure
  means the code depends on timing - most likely the memory-map refresh loop.
  `check-fat` is the same without `parted` and `mtools`, for Windows. Every
  boot starts from a fresh copy of the firmware's variable store.
- **`make jitter` measures the kernel alone**: QEMU's `-icount` lets time pass
  by the instruction, so the host cannot make a tick late. The self-tests'
  output is identical on every run, which makes it the thing to compare before
  and after a change. It has no caches or bus delays, so it is not a
  prediction for real hardware.

## Installed: `kernel/dev/part.c`, `kernel/fs/sysvol.c`, `update`

README's [Installing](README.md#installing) has the design; these are the
places to look.

- **`part_init()`** (`part.c`) runs once, from `sysvol_init()` or
  `persist_init()` whichever is first: `ahci_init()` (which also finds the
  NVMe drives), then each disk's table. Until a disk has been scanned it is
  `DISK_TABLE_UNKNOWN`, so nothing can be written to it before.
- **`part_write_allowed()`** is called by `disk_write()` in `ahci.c` for every
  write. It is the whole guarantee: a disk with a table is written only
  inside a partition `part_open_write()` was called for, and that is called
  in two places, `installed_home()` in `persist.c` and `sysvol_init()`.
- **`blkdev_t`** is what `fat32.c` reads and writes through: a disk, a base,
  a length. `fat32_mount()` takes one and keeps it in a volume of its own;
  every operation starts by making its node's volume the current one.
- **`sysvol_init(bi)`** (`sysvol.c`), called from `kernel_main` before
  `persist_init()`: finds the partition by the GUID the loader passed, mounts
  its `\system` on `/system` read-only, and if this boot is an update's try
  starts the `boot-ok` task, which confirms it in `boot.cfg` once the desktop
  has been up for five seconds. `vfs.c` treats any node that covers a
  directory as a mount root, which is what lets a directory, not only a
  filesystem's root, be mounted.
- **`cmd_update.c`**: `install()` is the update, in the order its comment
  gives; `cmd_rollback()`, `cmd_status()`, `cmd_check()` the rest.
  `cmd_disk.c` is `disks`.

---

## `kernel/dev/rtw89/` — the RTL8852BE

A port of Linux's rtw89 at v6.12, the 8852B's PCI Express paths only.
Realtek's functions are kept as they are - 525 of them identical to
Linux's but for whitespace, 78 changed (mac80211's state replaced by
the driver's own, the regulatory domain fixed at world-wide, other
chips' branches gone, a static function shared between files; the
larger changes commented where they are) - through `compat.h`,
the few pieces of Linux's vocabulary they are written in, and `core.h`,
Linux's `struct rtw89_dev` and its ops tables cut down to one chip, one
bus, one interface. Read `rtw89.h`, then `main.c`, whose comments follow
the bring-up in Linux's order: the PCI probe (`rtw89_pci_probe`: rings,
then `rtw89_chip_info_setup`: chip version, firmware, efuse), then what
mac80211 does when the interface comes up (`rtw89_core_start`,
`add_interface`, the receive filter, the channel). The rings (the second
half of `pci.c`) are nyrf's own: Linux's socket buffers become buffers
allocated once below 4 GiB; a frame is copied into its WD page's buffer,
and the page is the chip's until its release report comes back.

No interrupts: one task polls the receive ring, the release reports and
the chip's error status every millisecond. A failure anywhere stops the
chip - DMA, power and bus mastering off, memory freed - and says why;
the station is told of the radio only once it has listened on 1, 6, 11
and 36. `tools/test/rtw89_test.c` runs the driver against a simulated
chip on the host.

---

## `userland/bin/cc/` - the compiler

cc is one translation unit: `cc.c` is the driver and includes the parts,
and `c.c` and `as.c` include the parts they share (`cc/cc.h` lists them).
Read `cc/cc.h` first - the records each pass hands to the next - then the
passes in order: `lex.c`, `pp.c`, `parse.c` with `type.c` and `init.c`,
`gen.c`, then `object.c` and `link.c`.

- **No assembler between the tree and the bytes.** `gen.c` has an encoder
  of its own (`op_mem`, `op_reg`): an instruction is its prefixes, REX,
  opcode and ModRM. Labels within a function are patched when it ends;
  addresses of globals are relocations in the object, written in by
  `object.c`'s linker.
- **Recovery is a jump.** An error longjmps (`__builtin_setjmp`, which cc
  implements itself, so it builds itself) to the recovery point of the
  statement or declaration being read; `resync()` skips to where the next
  one starts.
- **The REPL's layout** (`persist` in `object.c`) gives every global,
  string and the heap an address that survives between links, which is
  what lets `c` hand one entry's memory to the next.
- **cc's own convention**, not System V's: arguments in eight-byte stack
  slots, which every function a program has uses, since cc compiles them
  all - the C library too, from source, each time.

## Where the next work goes

Done: features 1-4 of the research document - UEFI boot, descriptor tables and
interrupt controllers, memory management, the calibrated tick and the
deterministic scheduler - the measuring part of feature 7, and POC 2's input
and terminal (feature 6, stage a): PS/2 keyboard and mouse, the serial line,
and nysh. Since then feature 5, graphics, has grown into a desktop - a
compositor with a back buffer and damage tracking, windows, apps, TrueType
text - and the system has files, from an initrd, and a home directory kept on
disk. Next: the reference game as a scheduled task, drawing into a window on
a period of its own; then user mode, and a filesystem on the disk.

Code (`kernel/gui/code/`) keeps one rule: the desktop task only draws and
handles keys. Anything that may take long - cc's checks, the C index, a
search in files, Claude's replies, saving a large file - is a `code_job_t`
on a task of its own, which fills its own memory and sets `done`; the
desktop's tick takes the result. A job whose owner has gone is `orphan`
and frees itself. Its known gaps: the chat's Markdown is its own rather than
`kernel/gui/markdown.c`; references and rename go by tokens, not types; the
C parser does not expand macros.
