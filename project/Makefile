# nyrf OS build.
#
#   make            build BOOTX64.EFI, kernel.elf and the GPT disk image
#   make run        boot the image in QEMU with OVMF; the serial line is a
#                   second console for the shell
#   make run-fat    same, but with QEMU's virtual FAT (no parted/mtools needed)
#   make debug      boot halted with a GDB stub on :1234
#   make check      ten scripted shell sessions under deterministic time,
#                   every criterion in README.md judged
#   make check-hw   the same sessions with hardware virtualisation, for real
#                   CPU numbers (ACCEL=whpx on Windows, kvm on Linux)
#   make check-wifi the Wi-Fi station end to end: WPA2's test vectors on the
#                   host, then a simulated radio and access points in QEMU
#   make check-boot ten headless boots to the shell, the boot consistency test
#   make check-fat  same, but with QEMU's virtual FAT (no parted/mtools needed)
#   make jitter     one boot on a simulated clock: the kernel's own jitter
#                   without the host's, and the same numbers every time
#   make dist       a release in dist/: kernel, initrd, loader, manifest,
#                   nyrf-usb.img and the installers
#   make check-install  the installed layout in QEMU: menu, home, update,
#                   rollback, NVMe, and no write outside nyrf's partitions
#   make packages   dist/packages/: an .npk for each packages/<name>/ and
#                   packages.txt, the index the Store and pkg read
#   make clean      remove build/
#
# Toolchains:
#   make                    GNU: mingw-w64 GCC for the EFI side, GCC/ld for ELF
#   make TOOLCHAIN=clang    Clang/LLD for both
#   make TOOLCHAIN=zig      Clang compiles, Zig links the kernel. This is the
#                           one that works on Windows: mingw binutils cannot
#                           emit ELF at all, and the LLD that MSYS2 ships is
#                           built COFF-only, so neither can link kernel.elf.
#                           Zig bundles an LLD with the ELF backend included.

# Three flavours of assignment appear below, and the difference matters:
#   ?=  set only if not already set, so the environment or the command line
#       wins - this is what makes `make TOOLCHAIN=zig` work
#   :=  evaluated once, here and now
#   =   evaluated every time it is used, which is why the *_LINK variables
#       below can be defined before the tools they name are chosen
TOOLCHAIN ?= gcc
BUILD     := build
ESP       := $(BUILD)/esp

NASM  ?= nasm
QEMU  ?= qemu-system-x86_64
ZIG   ?= zig

CLANG_EFI  := clang --target=x86_64-unknown-windows
CLANG_KERN := clang --target=x86_64-unknown-none-elf

ifeq ($(TOOLCHAIN),clang)
  EFI_CC      := $(CLANG_EFI)
  EFI_LINK     = $(EFI_CC) -nostdlib -fuse-ld=lld \
                 -Wl,-subsystem:efi_application -Wl,-entry:efi_main
  KERNEL_CC   := $(CLANG_KERN)
  KERNEL_LINK  = ld.lld -nostdlib -static -no-pie \
                 -z max-page-size=0x1000 -T kernel/link.ld
else ifeq ($(TOOLCHAIN),zig)
  EFI_CC      := $(CLANG_EFI)
  EFI_LINK     = $(EFI_CC) -nostdlib -fuse-ld=lld \
                 -Wl,-subsystem:efi_application -Wl,-entry:efi_main
  KERNEL_CC   := $(CLANG_KERN)
  # zig cc drives its own bundled LLD, so the linker script and -z go through
  # -Wl, rather than being passed to the linker directly. The cache directory
  # is pinned into build/ because zig cannot always work out where AppData is
  # when it is launched from an MSYS2 make.
  KERNEL_LINK  = ZIG_GLOBAL_CACHE_DIR=$(BUILD)/.zig-cache \
                 ZIG_LOCAL_CACHE_DIR=$(BUILD)/.zig-cache \
                 $(ZIG) cc -target x86_64-freestanding-none -nostdlib -static \
                 -no-pie -Wl,-T,kernel/link.ld -Wl,-z,max-page-size=0x1000
else
  EFI_CC      := x86_64-w64-mingw32-gcc
  EFI_LINK     = $(EFI_CC) -nostdlib \
                 -Wl,--subsystem,10 -Wl,--entry=efi_main -Wl,--no-insert-timestamp
  KERNEL_CC   := gcc
  KERNEL_LINK  = ld -nostdlib -static -no-pie \
                 -z max-page-size=0x1000 -T kernel/link.ld
endif

# Freestanding in both halves: no libc, no stack protector, and no red zone,
# because an interrupt would silently corrupt it.
COMMON_CFLAGS := -std=c11 -Wall -Wextra -O2 -ffreestanding \
                 -fno-stack-protector -fno-stack-check -mno-red-zone \
                 -fno-strict-aliasing -Iinclude

# -fshort-wchar keeps L"" literals 16 bit, which is what UEFI expects.
EFI_CFLAGS := $(COMMON_CFLAGS) -fshort-wchar

# No SSE in the kernel: the POC never enables it, and letting GCC vectorise the
# drawing loop would fault on the first xmm instruction.
# KERNEL_CFLAGS_EXTRA is a hook for one-off defines from the command line,
# without editing this file:
#   make run-fat KERNEL_CFLAGS_EXTRA=-DNYRF_TEST_FAULT=2
#
# -mcmodel=kernel because the kernel is linked in the top 2 GiB of the address
# space (see kernel/link.ld). The default small model assumes every symbol is
# below 2 GiB and would fail to link with relocation overflows; the kernel
# model assumes the opposite, so addresses still fit sign-extended 32-bit
# immediates.
KERNEL_CFLAGS := $(COMMON_CFLAGS) -fno-pic -fno-pie -mgeneral-regs-only \
                 -mcmodel=kernel $(KERNEL_CFLAGS_EXTRA)

# The one exception: the JavaScript engine (kernel/js/) and the DOM (dom.c),
# whose numbers are doubles. They are compiled with SSE2 and run only on the
# tasks that have FPU state of their own - a page's script task - which the
# scheduler saves and loads for them (sched_fpu_kernel(), kernel/sched/sched.c).
# Nothing else may call into them: no other code in the kernel is allowed
# to touch the vector registers.
KERNEL_JS_CFLAGS := $(filter-out -mgeneral-regs-only,$(KERNEL_CFLAGS)) -msse2 -mfpmath=sse -fno-math-errno

# Globbed, so a new .c or .asm anywhere in the tree needs no edit here.
#
# serial.c lives under kernel/dev but is compiled into both halves: it is the
# only output channel that survives ExitBootServices, so the bootloader needs
# it too. Two compilations, two ABIs, two object suffixes.
#
# The $(SRC:%.c=$(BUILD)/%.o) form is a substitution reference: it rewrites
# every name in the list, so boot/main.c becomes build/boot/main.efi.o. The
# object tree therefore mirrors the source tree under build/, which is why the
# pattern rules below have to mkdir before compiling.
BOOT_SRC   := $(wildcard boot/*.c) kernel/dev/serial.c
BOOT_OBJ   := $(BOOT_SRC:%.c=$(BUILD)/%.efi.o)

KERNEL_SRC := $(wildcard kernel/*.c kernel/*/*.c kernel/*/*/*.c)
KERNEL_ASM := $(wildcard kernel/*.asm kernel/*/*.asm kernel/*/*/*.asm)
KERNEL_OBJ := $(KERNEL_ASM:%.asm=$(BUILD)/%.asm.o) \
              $(KERNEL_SRC:%.c=$(BUILD)/%.k.o)

EFI_APP := $(BUILD)/BOOTX64.EFI
KERNEL  := $(BUILD)/kernel.elf
IMAGE   := $(BUILD)/nyrf-os.img

# OVMF ships under a different path on every distribution.
OVMF_CANDIDATES := /usr/share/OVMF/OVMF_CODE.fd \
                   /usr/share/edk2/ovmf/OVMF_CODE.fd \
                   /usr/share/edk2-ovmf/x64/OVMF_CODE.fd \
                   /usr/share/qemu/edk2-x86_64-code.fd \
                   /opt/homebrew/share/qemu/edk2-x86_64-code.fd \
                   /ucrt64/share/qemu/edk2-x86_64-code.fd \
                   /clang64/share/qemu/edk2-x86_64-code.fd \
                   /mingw64/share/qemu/edk2-x86_64-code.fd
OVMF_CODE ?= $(firstword $(wildcard $(OVMF_CANDIDATES)))
OVMF_VARS_CANDIDATES := /usr/share/OVMF/OVMF_VARS.fd \
                        /usr/share/edk2/ovmf/OVMF_VARS.fd \
                        /usr/share/edk2-ovmf/x64/OVMF_VARS.fd \
                        /usr/share/qemu/edk2-i386-vars.fd \
                        /ucrt64/share/qemu/edk2-i386-vars.fd \
                        /clang64/share/qemu/edk2-i386-vars.fd \
                        /mingw64/share/qemu/edk2-i386-vars.fd
OVMF_VARS ?= $(firstword $(wildcard $(OVMF_VARS_CANDIDATES)))

# The firmware writes to its variable store, and what it saves - a boot order,
# for one - changes the next boot. That is right for run and debug, which behave
# like one machine being switched on again. The tests instead copy a fresh store
# before every boot, so that no run can depend on the one before it, or on a
# boot order left over from weeks ago that leads to the UEFI shell.
VARS_FILE := $(BUILD)/OVMF_VARS.fd
check-boot check-fat jitter: VARS_FILE := $(BUILD)/OVMF_VARS-test.fd

# = and not :=, so that the line above is seen when a recipe expands it.
QEMU_FLAGS = -machine q35 -m 512M -cpu qemu64 -net none \
             -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
             -drive if=pflash,format=raw,file=$(VARS_FILE)

# QEMU on Windows cannot enumerate a vvfat directory whose path contains
# non-ASCII characters. It does not report an error either - it just presents
# an empty volume, and the firmware drops to the UEFI shell. cygpath -ws gives
# the 8.3 short form of the path, which is always plain ASCII. Off Windows
# there is no cygpath and the path is used unchanged.
ESP_QEMU := $(or $(shell cygpath -w -s "$(CURDIR)/$(ESP)" 2>/dev/null),$(ESP))

# fat:rw: also needs a temporary overlay file, which QEMU creates in TEMP. A
# native Windows program launched through the MSYS2 runtime - by make, here -
# can receive an empty TEMP, and QEMU then tries C:\ and fails with
# "Permission denied". Handing it the MSYS2 /tmp explicitly avoids that.
# Elsewhere there is no cygpath and this expands to nothing.
TMP_WIN  := $(shell cygpath -w /tmp 2>/dev/null)
QEMU_ENV := $(if $(TMP_WIN),env TEMP="$(TMP_WIN)" TMP="$(TMP_WIN)",)

PYTHON ?= $(or $(shell command -v python3 2>/dev/null),python)

# .PHONY marks targets that are actions rather than files, so make runs them
# even if a file of that name ever appears in the directory.
#
# .DELETE_ON_ERROR removes a target whose recipe failed partway. Without it a
# half-written disk image would be left behind looking newer than its sources,
# and the next make would consider it up to date and boot it.
.PHONY: all run run-fat debug check check-hw check-wifi check-boot check-fat jitter clean
.DELETE_ON_ERROR:

all: $(IMAGE)

# -- bootloader: PE32+, EFI application subsystem ---------------------------
#
# The automatic variables in the recipes below are make's shorthand:
#   $@  the target being built
#   $<  the first prerequisite (the .c file, in a pattern rule)
#   $^  all prerequisites (every .o, in the link rules)
# $(dir $@) is the target's directory, created first because make will not
# create it and the object tree mirrors the source tree.
#
# A PE32+ binary with the EFI application subsystem is what the firmware will
# load; that is the entire difference between this and an ordinary executable.

$(BUILD)/%.efi.o: %.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(EFI_APP): $(BOOT_OBJ)
	@mkdir -p $(dir $@)
	$(EFI_LINK) $^ -o $@

# -- kernel: ELF64, fixed physical address ----------------------------------
#
# Note the kernel link rule depends on kernel/link.ld as well as the objects,
# so editing the layout relinks. The .asm rule runs NASM with -f elf64 to match
# the C objects; a mismatch there fails at link time rather than at boot.

$(BUILD)/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/%.k.o: %.c
	@mkdir -p $(dir $@)
	$(KERNEL_CC) $(KERNEL_CFLAGS) -MMD -MP -c $< -o $@

# SSE for these alone (see KERNEL_JS_CFLAGS): a more specific pattern wins.
$(BUILD)/kernel/js/%.k.o: kernel/js/%.c
	@mkdir -p $(dir $@)
	$(KERNEL_CC) $(KERNEL_JS_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/kernel/web/dom.k.o: kernel/web/dom.c
	@mkdir -p $(dir $@)
	$(KERNEL_CC) $(KERNEL_JS_CFLAGS) -MMD -MP -c $< -o $@

# Every object also depends on the headers it included, as the compiler
# wrote them down (-MMD): change a structure in a header, and everything that
# uses it is rebuilt, instead of linking objects that disagree on its layout.
-include $(KERNEL_OBJ:.o=.d)

$(KERNEL): $(KERNEL_OBJ) kernel/link.ld
	@mkdir -p $(dir $@)
	$(KERNEL_LINK) $(KERNEL_OBJ) -o $@

# -- the version ---------------------------------------------------------------
#
# Compiled into the kernel (kernel/version.c) and the loader (boot/system.c),
# shown by update status and About, and written into a release's manifest:
# make VERSION=v0.1.0, or by default what git describe says - the tag of a
# release, or the tag and the commits since. Only those two objects see it,
# and build/version.txt changes only when it does, so a new version rebuilds
# two files rather than everything.
VERSION ?= $(or $(shell git describe --tags --always --dirty 2>/dev/null),unknown)
VERSION_STAMP := $(BUILD)/version.txt

.PHONY: FORCE
$(VERSION_STAMP): FORCE
	@mkdir -p $(BUILD)
	@echo '$(VERSION)' | cmp -s - $@ || echo '$(VERSION)' > $@

$(BUILD)/kernel/version.k.o: $(VERSION_STAMP)
$(BUILD)/kernel/version.k.o: KERNEL_CFLAGS += -DNYRF_VERSION='"$(VERSION)"'
$(BUILD)/boot/system.efi.o: $(VERSION_STAMP)
$(BUILD)/boot/system.efi.o: EFI_CFLAGS += -DNYRF_VERSION='"$(VERSION)"'

# -- ESP layout, shared by both image targets -------------------------------

.PHONY: esp
# -- the initial filesystem ---------------------------------------------------
#
# Everything under rootfs/ becomes the system's starting files: a ustar
# archive the bootloader loads whole and the kernel unpacks into its RAM
# filesystem (kernel/fs/tar.c). ustar because it is the simplest format that
# keeps directories; owner and group are left out because they mean nothing
# to the kernel, and so the archive does not change with whoever builds it.
INITRD       := $(BUILD)/initrd.tar
ROOTFS_FILES := $(shell find rootfs -type f 2>/dev/null)

# -- user programs: userland/, into the initrd's /bin ------------------------
#
# Built with the kernel's own compiler, against nyrf's small libc
# (userland/lib), linked at 4 MiB (userland/user.ld) as static ELF64
# executables the kernel loads in ring 3 (kernel/proc/). With floating
# point: SSE2 for doubles, its registers kept per program by the scheduler.
USER_CFLAGS  := -std=c11 -Wall -Wextra -O2 -ffreestanding -fno-builtin \
                -fno-stack-protector -fno-stack-check -fno-pic -fno-pie \
                -msse2 -mfpmath=sse -fno-math-errno -Iuserland/include
USER_LINK     = $(subst kernel/link.ld,userland/user.ld,$(KERNEL_LINK))
USER_LIB_OBJ := $(BUILD)/userland/lib/crt0.asm.o $(patsubst userland/lib/%.c,$(BUILD)/user/lib/%.o,$(wildcard userland/lib/*.c))
USER_PROGS   := $(basename $(notdir $(wildcard userland/bin/*.c)))
USER_BINS    := $(USER_PROGS:%=$(BUILD)/userroot/bin/%)
# Python and Lua, interpreters of our own: too big for one file, each is
# userland/<name>/*.c over the layer both stand on (userland/lang/).
LANG_PROGS   := python lua
LANG_COMMON  := $(patsubst userland/%.c,$(BUILD)/user/%.o,$(wildcard userland/lang/*.c))
LANG_OBJ      = $(patsubst userland/%.c,$(BUILD)/user/%.o,$(wildcard userland/$(1)/*.c)) $(LANG_COMMON)
USER_BINS    += $(LANG_PROGS:%=$(BUILD)/userroot/bin/%)
# The programs cc can compile on nyrf itself, their source in /usr/src -
# cc's own among them, with its parts in /usr/src/cc.
CC_SOURCES   := hello primes guess words dirtree snake sysinfo sysbench fault fstest calc mandel cc c make as
CC_SRC_FILES := $(CC_SOURCES:%=$(BUILD)/userroot/usr/src/%.c) \
                $(patsubst userland/bin/cc/%,$(BUILD)/userroot/usr/src/cc/%,$(wildcard userland/bin/cc/*))

$(BUILD)/userroot/usr/src/%.c: userland/bin/%.c
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/userroot/usr/src/cc/%: userland/bin/cc/%
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/user/%.o: userland/%.c userland/include/nyrf.h
	@mkdir -p $(dir $@)
	$(KERNEL_CC) $(USER_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/userroot/bin/%: $(BUILD)/user/bin/%.o $(USER_LIB_OBJ) userland/user.ld
	@mkdir -p $(dir $@)
	$(USER_LINK) -o $@ $(USER_LIB_OBJ) $<

$(BUILD)/userroot/bin/python: $(call LANG_OBJ,python) $(USER_LIB_OBJ) userland/user.ld
	@mkdir -p $(dir $@)
	$(USER_LINK) -o $@ $(USER_LIB_OBJ) $(call LANG_OBJ,python)

$(BUILD)/userroot/bin/lua: $(call LANG_OBJ,lua) $(USER_LIB_OBJ) userland/user.ld
	@mkdir -p $(dir $@)
	$(USER_LINK) -o $@ $(USER_LIB_OBJ) $(call LANG_OBJ,lua)

# Programs of more than one file: each directory userland/apps/<name>/ is
# one program, /bin/<name>, made of every .c in it (a game, an
# interpreter). Its headers are its own; it gets the same libc.
USER_APPS     := $(notdir $(wildcard userland/apps/*))
USER_APP_BINS := $(USER_APPS:%=$(BUILD)/userroot/bin/%)
app_objs       = $(patsubst userland/%.c,$(BUILD)/user/%.o,$(wildcard userland/apps/$(1)/*.c))

define USER_APP_RULE
$(BUILD)/userroot/bin/$(1): $(call app_objs,$(1)) $(USER_LIB_OBJ) userland/user.ld
	@mkdir -p $$(dir $$@)
	$$(USER_LINK) -o $$@ $(USER_LIB_OBJ) $(call app_objs,$(1))
endef
$(foreach a,$(USER_APPS),$(eval $(call USER_APP_RULE,$(a))))

# The headers each user object included, as the compiler wrote them down.
-include $(shell find $(BUILD)/user -name '*.d' 2>/dev/null)

# js: the JavaScript engine's own sources (kernel/js/), compiled again as
# part of a program - they name nothing of the kernel's.
JS_ENGINE_SRC := $(wildcard kernel/js/*.c)
JS_USER_OBJ   := $(JS_ENGINE_SRC:kernel/js/%.c=$(BUILD)/user/js/%.o)

$(BUILD)/user/js/%.o: kernel/js/%.c
	@mkdir -p $(dir $@)
	$(KERNEL_CC) $(USER_CFLAGS) -Iinclude -MMD -MP -c $< -o $@

$(BUILD)/user/bin/js.o: userland/bin/js.c userland/include/nyrf.h include/kernel/js.h
	@mkdir -p $(dir $@)
	$(KERNEL_CC) $(USER_CFLAGS) -Iinclude -MMD -MP -c $< -o $@

$(BUILD)/userroot/bin/js: $(BUILD)/user/bin/js.o $(JS_USER_OBJ) $(USER_LIB_OBJ) userland/user.ld
	@mkdir -p $(dir $@)
	$(USER_LINK) -o $@ $(USER_LIB_OBJ) $(BUILD)/user/bin/js.o $(JS_USER_OBJ)

# The packages come with nyrf too (include/kernel/pkg.h): built into
# /usr/share/packages of the initrd, the Store's built-in source, and
# installed in the initrd's home - which is the home of a development
# boot, and what a new home disk or USB stick is given on its first start.
BUILTIN_PKGS := $(BUILD)/userroot/usr/share/packages/packages.txt
BUILTIN_INST := $(BUILD)/userroot/home/root/.local/var/pkg/installed

$(INITRD): $(ROOTFS_FILES) $(USER_BINS) $(USER_APP_BINS) $(CC_SRC_FILES) $(BUILTIN_PKGS) $(BUILTIN_INST)
	@mkdir -p $(BUILD) $(BUILD)/userroot
	tar --format=ustar --owner=0 --group=0 -cf $@ -C rootfs . -C $(abspath $(BUILD)/userroot) .

# -- packages: what the Store and `pkg` install ----------------------------
#
# A package is a directory packages/<name>/ with a PKG file (include/
# kernel/pkg.h has the format): what it is called, its version, what it
# runs, and bin=, the programs of /bin it carries. Its own programs, not
# in /bin at all, are src/<prog>.c, built here like userland's. An icon is
# its icon.png, or a drawing of tools/pkgicons.py named by icon=. Adding a
# package is adding a directory; tools/mkpkg.py does the rest, into
# dist/packages/, which a release uploads whole: the default source is
# that release's packages.txt, the .npk files beside it.
PKG_DIRS   := $(patsubst %/PKG,%,$(wildcard packages/*/PKG))
PKG_SRC    := $(wildcard packages/*/src/*.c)
pkg_of      = $(word 2,$(subst /, ,$(1)))
PKG_OWN    := $(foreach s,$(PKG_SRC),$(BUILD)/pkgbin/$(call pkg_of,$(s))/$(basename $(notdir $(s))))
PKG_OUT    ?= dist/packages

define PKG_PROG_RULE
$(BUILD)/pkgobj/$(1)/$(2).o: packages/$(1)/src/$(2).c userland/include/nyrf.h
	@mkdir -p $$(dir $$@)
	$$(KERNEL_CC) $$(USER_CFLAGS) -c $$< -o $$@
$(BUILD)/pkgbin/$(1)/$(2): $(BUILD)/pkgobj/$(1)/$(2).o $(USER_LIB_OBJ) userland/user.ld
	@mkdir -p $$(dir $$@)
	$$(USER_LINK) -o $$@ $(USER_LIB_OBJ) $$<
endef
$(foreach s,$(PKG_SRC),$(eval $(call PKG_PROG_RULE,$(call pkg_of,$(s)),$(basename $(notdir $(s))))))

.PHONY: packages
packages: $(USER_BINS) $(USER_APP_BINS) $(PKG_OWN)
	$(PYTHON) tools/mkpkg.py --bin $(BUILD)/userroot/bin --own $(BUILD)/pkgbin --out $(PKG_OUT) $(PKG_DIRS)

# The same packages, for the initrd: what the Store offers with no
# network, and what make dist installs into the stick's home.
PKG_INPUTS := $(wildcard packages/*/PKG packages/*/icon.png packages/*/files/* packages/*/files/*/*)
$(BUILTIN_PKGS): $(USER_BINS) $(USER_APP_BINS) $(PKG_OWN) $(PKG_INPUTS) tools/mkpkg.py tools/pkgicons.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/mkpkg.py --bin $(BUILD)/userroot/bin --own $(BUILD)/pkgbin --out $(dir $@) $(PKG_DIRS) >/dev/null
$(BUILTIN_INST): $(BUILTIN_PKGS) tools/nyrfimg.py
	rm -rf $(BUILD)/userroot/home/root/.local
	$(PYTHON) tools/nyrfimg.py install $(dir $(BUILTIN_PKGS)) $(BUILD)/userroot/home/root >/dev/null
	@touch $@

esp: $(EFI_APP) $(KERNEL) $(INITRD)
	@mkdir -p $(ESP)/EFI/BOOT
	cp $(EFI_APP) $(ESP)/EFI/BOOT/BOOTX64.EFI
	cp $(KERNEL) $(ESP)/kernel.elf
	cp $(INITRD) $(ESP)/initrd.tar

# -- GPT disk image with a FAT32 ESP, built without root ---------------------
#
# "Without root" is the point: the usual way to build a bootable image is to
# loop-mount a partition, which needs privileges. Instead the partition is
# built as a standalone file with mtools (mformat/mmd/mcopy write FAT directly,
# no mount involved), then dd'd into the right offset of the disk image.
#
# The sizes line up deliberately: a 64 MiB disk, a 63 MiB partition, written at
# a 1 MiB seek - matching the 1MiB start that parted was told to use. Change
# one and the other two have to follow.
#
# The firmware finds the result by convention alone: a GPT disk, a partition
# flagged esp, a FAT filesystem, and an executable at the hardcoded fallback
# path /EFI/BOOT/BOOTX64.EFI. No boot entry or NVRAM variable is involved,
# which is exactly why the image is portable to real hardware.

$(IMAGE): esp
	dd if=/dev/zero of=$(IMAGE) bs=1M count=64 status=none
	parted -s $(IMAGE) mklabel gpt
	parted -s $(IMAGE) mkpart ESP fat32 1MiB 100%
	parted -s $(IMAGE) set 1 esp on
	dd if=/dev/zero of=$(BUILD)/part.img bs=1M count=63 status=none
	mformat -i $(BUILD)/part.img -F -v NYRFOS ::
	mmd -i $(BUILD)/part.img ::/EFI ::/EFI/BOOT
	mcopy -i $(BUILD)/part.img $(EFI_APP) ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $(BUILD)/part.img $(KERNEL) ::/kernel.elf
	mcopy -i $(BUILD)/part.img $(INITRD) ::/initrd.tar
	dd if=$(BUILD)/part.img of=$(IMAGE) bs=1M seek=1 conv=notrunc status=none
	@echo "built $(IMAGE)"

# -- a release -----------------------------------------------------------------
#
# make dist: what a GitHub release carries (.github/workflows/release.yml),
# in dist/ - the kernel, the initrd and the loader (nyrfboot.efi, the same
# program as BOOTX64.EFI); manifest.txt, which gives each one's size and
# SHA-256, for update and the loader to check them against; nyrf-usb.img,
# a GPT disk laid out as an installed laptop is - ESP, nyrf-system with
# slot a, nyrf-home - to flash onto a USB stick; and the installers.
#
# tools/nyrfimg.py builds the image with nothing but Python: no parted, no
# mtools, no root. RELEASE_BASE, set by the workflow, is the release's own
# download URL, written into the manifest so that update fetches the files
# of the version the manifest names, not of whatever is latest by then.
DIST         ?= dist
RELEASE_BASE ?=
DIST_FILES   := $(DIST)/kernel.elf $(DIST)/initrd.tar $(DIST)/nyrfboot.efi

.PHONY: dist dist-files
dist-files: $(EFI_APP) $(KERNEL) $(INITRD)
	@mkdir -p $(DIST)
	cp $(KERNEL) $(DIST)/kernel.elf
	cp $(INITRD) $(DIST)/initrd.tar
	cp $(EFI_APP) $(DIST)/nyrfboot.efi
	$(PYTHON) tools/nyrfimg.py manifest $(DIST)/manifest.txt --version '$(VERSION)' \
	  $(if $(RELEASE_BASE),--base '$(RELEASE_BASE)') $(DIST_FILES)

# The stick's home: 3 GiB, so the whole image fits a 4 GB stick; nearly
# empty, it gzips to almost nothing for the release - just the built-in
# packages, installed, so they are apps from the first start. make dist
# USB_HOME_MIB=128 for a small one to test with.
USB_HOME_MIB ?= 3072

dist: dist-files
	$(PYTHON) tools/nyrfimg.py usb $(DIST)/nyrf-usb.img --dist $(DIST) --home-mib $(USB_HOME_MIB) \
	  --packages $(dir $(BUILTIN_PKGS))
	cp tools/install-windows.ps1 tools/uninstall-windows.ps1 tools/install-linux.sh ../INSTALL.md $(DIST)/
	@echo "dist: nyrf $(VERSION) in $(DIST)/"

# -- the installed layout, tested -----------------------------------------------
#
# make check-install: an installed nyrf, end to end, in QEMU with OVMF
# (tools/installtest.py). A disk laid out like the laptop's - ESP with a
# stand-in Windows Boot Manager, MSR, Windows, its recovery partition,
# XBOOTLDR, Linux, then nyrf-system and nyrf-home - boots through the menu,
# keeps its home across reboots, takes an update from a second build,
# confirms it, and rolls back from a third build that is broken two ways;
# then boots again as an NVMe drive. Every partition that is not nyrf's is
# checked to be byte for byte what it was. The three builds have test
# version numbers of their own, each in its own build directory.
ITEST := $(BUILD)/itest

$(BUILD)/fakeboot.efi: $(BUILD)/tools/fakeboot.efi.o $(BUILD)/kernel/dev/serial.efi.o
	$(EFI_LINK) $^ -o $@

.PHONY: check-install
check-install: $(BUILD)/fakeboot.efi
	$(MAKE) BUILD=$(ITEST)/a DIST=$(ITEST)/dist-a VERSION=v0.9.0-test dist-files
	$(MAKE) BUILD=$(ITEST)/b DIST=$(ITEST)/dist-b VERSION=v0.9.1-test dist-files
	$(MAKE) BUILD=$(ITEST)/c DIST=$(ITEST)/dist-c VERSION=v0.9.2-broken \
	  KERNEL_CFLAGS_EXTRA=-DNYRF_TEST_FAULT=1 dist-files
	$(PYTHON) tools/installtest.py --dist-a $(ITEST)/dist-a --dist-b $(ITEST)/dist-b \
	  --dist-c $(ITEST)/dist-c --fake $(BUILD)/fakeboot.efi --out $(ITEST)

$(BUILD)/OVMF_VARS.fd:
	@mkdir -p $(BUILD)
	@test -n "$(OVMF_VARS)" || { echo "OVMF_VARS.fd not found; set OVMF_VARS=..."; exit 1; }
	cp $(OVMF_VARS) $@

# -- running ----------------------------------------------------------------

# The desktop draws every frame on the CPU, so it wants a real one: the
# host's hypervisor when there is one (KVM), the emulator if not. The tests
# set their own; make run RUN_ACCEL= runs on the emulator alone.
RUN_ACCEL ?= $(if $(wildcard /dev/kvm),-accel kvm -accel tcg,)

# A second disk keeps the home directory (kernel/fs/persist.c): blank at
# first, so the kernel formats it FAT32 and copies the initrd's home onto
# it; outside build/, so make clean leaves it. It opens on the host as it
# is (mdir -i home.img ::, or tools/homefs.py). Delete it for a home
# directory as the initrd has it.
HOME_DISK ?= home.img

# The machine a person runs has a network card: QEMU's user-mode network,
# NAT to the host's, and DHCP and DNS on 10.0.2.x (kernel/net/). make check
# keeps -net none, so the network is never part of what it measures.
# Port 8080 forwarded from the host, for `serve` (kernel/net/httpd.c): the
# folder it shares at http://localhost:8080.
RUN_NET   ?= -nic user,model=e1000,hostfwd=tcp::8080-:8080
# And a sound card: HD Audio, out through the host's own sound (DirectSound
# on Windows, PulseAudio elsewhere); RUN_AUDIO= for none.
AUDIO_DRV ?= $(if $(filter Windows_NT,$(OS)),dsound,pa)
RUN_AUDIO ?= -audiodev $(AUDIO_DRV),id=snd0 -device ich9-intel-hda -device hda-output,audiodev=snd0
# USB in place of PS/2, as a machine without an 8042 has it: make run
# RUN_USB=1. QEMU hands the input to the newest keyboard and pointer, so the
# USB keyboard and tablet then carry all of it (kernel/dev/xhci.c).
RUN_USB    ?=
USB_DEVICES = -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0
# And four CPUs: the kernel on the first, programs on all (kernel/arch/x86_64/
# smp.c). make check keeps one, so the timing it measures is CPU 0 alone.
RUN_SMP    ?= -smp 4
RUN_FLAGS   = $(filter-out -net none,$(QEMU_FLAGS)) $(RUN_NET) $(RUN_AUDIO) $(RUN_SMP) $(if $(RUN_USB),$(USB_DEVICES))
HOME_DRIVE = -drive file=$(HOME_DISK),format=raw,if=none,id=home -device ide-hd,drive=home,bus=ide.1

$(HOME_DISK):
	dd if=/dev/zero of=$@ bs=1M count=64 2>/dev/null

run: $(IMAGE) $(BUILD)/OVMF_VARS.fd $(HOME_DISK)
	$(QEMU) $(RUN_FLAGS) $(RUN_ACCEL) -drive format=raw,file=$(IMAGE) $(HOME_DRIVE) -serial stdio

# Skips parted and mtools by letting QEMU present build/esp as a FAT volume.
run-fat: esp $(BUILD)/OVMF_VARS.fd $(HOME_DISK)
	$(QEMU_ENV) $(QEMU) $(RUN_FLAGS) $(RUN_ACCEL) -drive 'format=raw,file=fat:rw:$(ESP_QEMU)' $(HOME_DRIVE) -serial stdio

debug: $(IMAGE) $(BUILD)/OVMF_VARS.fd
	@echo "connect with: gdb $(KERNEL) -ex 'target remote :1234'"
	$(QEMU) $(QEMU_FLAGS) -drive format=raw,file=$(IMAGE) -serial stdio -s -S

# check-boot: ten consecutive boots to the shell, ten successes. A single
# failure means the code depends on timing - most likely in the memory map
# refresh loop. (make check, below, drives a whole session on each boot.)
#
# This is the POC's consistency criterion, and the reason it is ten runs rather
# than one: a firmware race shows up as an occasional failure, and a single
# green run proves nothing about a system whose whole premise is deterministic
# timing.
#
# The recipe is one long shell command - hence the trailing backslashes, which
# keep it in a single shell so that $$pass survives across the loop. $$ is an
# escaped $, passed through to the shell rather than expanded by make.
#
# -display none makes it headless, and the serial log goes to a file per run.
# `|| true` swallows the timeout's exit status so one hung run does not abort
# the loop; the grep for the kernel's last line is the real verdict, and the
# final `test` is what sets the exit code make reports. The log is emptied first:
# if QEMU does not even start, the previous run's log would pass the test.
#
# Each run also prints what the kernel measured: how the tick behaved with three
# busy tasks, and what a context switch cost. Here those numbers are mostly the
# host's. QEMU is a program like any other, and when the host wakes it late, the
# tick is late. They are shown, not judged - see the jitter target below.
#
# $(1) is the drive QEMU boots from.
define TEN_RUNS
	@pass=0; \
	for i in 1 2 3 4 5 6 7 8 9 10; do \
	  log=$(BUILD)/run-$$i.log; : > $$log; \
	  cp $(OVMF_VARS) $(VARS_FILE); \
	  timeout 30 $(QEMU_ENV) $(QEMU) $(QEMU_FLAGS) -drive 'format=raw,file=$(1)' \
	    -display none -serial file:$$log >/dev/null 2>&1 || true; \
	  if grep -q "\[shell\] ready" $$log; then \
	    pass=$$((pass+1)); echo "run $$i: PASS"; \
	    grep -E "load: (jitter|[0-9])|switch with" $$log; \
	  else \
	    echo "run $$i: FAIL (see $$log)"; \
	    grep -E "FATAL|vector=" $$log; \
	  fi; \
	done; \
	echo "$$pass/10 passed"; \
	test $$pass -eq 10
endef

check-boot: $(IMAGE) $(BUILD)/OVMF_VARS.fd
	$(call TEN_RUNS,$(IMAGE))

check-fat: esp $(BUILD)/OVMF_VARS.fd
	$(call TEN_RUNS,fat:rw:$(ESP_QEMU))

# The kernel's own jitter. With -icount QEMU stops following the host's clock
# and lets time pass by the instruction instead, 4 ns each (shift=2). The host
# can then be as late as it likes without the kernel noticing, so whatever
# jitter is left was caused by this code - by a section that keeps interrupts
# closed too long, for example - and it comes out the same on every run. That
# makes it the number to compare before and after a change.
#
# It is still not what real hardware will show: every instruction costs the
# same here, so caches, page walks and bus delays do not exist.
#
# No tick may be lost on a clock that cannot be late, hence the last grep.
jitter: esp $(BUILD)/OVMF_VARS.fd
	@log=$(BUILD)/jitter.log; : > $$log; \
	cp $(OVMF_VARS) $(VARS_FILE); \
	timeout 60 $(QEMU_ENV) $(QEMU) $(QEMU_FLAGS) -icount shift=2,sleep=off \
	  -drive 'format=raw,file=fat:rw:$(ESP_QEMU)' \
	  -display none -serial file:$$log >/dev/null 2>&1 || true; \
	grep -E "FATAL|vector=|(idle|load): |self-test: " $$log; \
	grep -q "\[shell\] ready" $$log && grep -q "(0 of them lost" $$log

# make check: ten consecutive runs, ten successes - POC 1's consistency
# criterion, kept: a single green run proves nothing about a system whose
# whole premise is deterministic timing.
#
# Each run is a whole scripted session, driven by tools/check.py over two TCP
# sockets: COM1, where it types commands and reads the shell's answers, and
# the QEMU monitor, where it types on the emulated PS/2 keyboard and takes the
# final screenshot. The session boots, types on the keyboard while three
# CPU-bound tasks run, runs `bench`, and judges every criterion in README.md.
# Logs land in build/check-N.log, the screenshot in build/screen.png.
#
# Why -icount. Without it the guest's clocks are the host's clocks, and a
# desktop OS delivers timer events to the emulator late whenever it likes -
# so a tick-jitter test would be measuring the host. -icount shift=0 makes
# virtual time advance by exactly one nanosecond per guest instruction, and
# sleep=off skips idle time instead of waiting it out. Every clock the kernel
# can see - TSC, HPET, LAPIC timer - then runs on that one virtual timebase,
# and any jitter or lost tick left in the numbers was put there by the kernel,
# which is the thing under test.
CHECK_RUNS  ?= 10
CHECK_BENCH ?= 10
# Quoted, because on Windows ESP_QEMU is a C:\... path and an unquoted
# backslash means nothing to the shell but "escape the next character".
CHECK_ARGS   = --qemu '$(QEMU)' --ovmf-code '$(OVMF_CODE)' --ovmf-vars '$(OVMF_VARS)' \
               --esp '$(ESP_QEMU)' --runs $(CHECK_RUNS) --bench $(CHECK_BENCH) \
               --logdir '$(BUILD)' --screenshot '$(BUILD)/screen.png'

check: esp
	$(PYTHON) tools/check.py $(CHECK_ARGS) --icount shift=0,sleep=off

# The same session on the real CPU through the host's hypervisor: the numbers
# only real silicon can give, such as what an interrupt and a switch cost.
# The timing criteria are printed but not judged, because the host's own
# scheduling is now inside every measurement - see README.md.
ACCEL ?= $(if $(wildcard /dev/kvm),kvm,whpx)

check-hw: esp
	$(PYTHON) tools/check.py $(CHECK_ARGS) --accel $(ACCEL)

# Wi-Fi, which QEMU cannot give a guest: first WPA2's cryptography against
# its published test vectors on the host (tools/test/wifi_crypto_test.c),
# then tools/wifitest.py - three boots under the host's hypervisor with a
# simulated radio talking to tools/wifi_ap_sim.py's access points: a scan,
# WPA3 refused, a wrong passphrase and the right one, DHCP, ping, DNS and
# TCP in CCMP, a group rekey, a deauthentication and beacon loss rejoined,
# off and on, a reboot that rejoins by itself, and a cable preferred.
HOST_CC ?= cc

check-wifi: esp
	$(QEMU_ENV) $(HOST_CC) -O1 -Wall -Wextra -I include -o $(BUILD)/wifi_crypto_test tools/test/wifi_crypto_test.c
	$(BUILD)/wifi_crypto_test
	$(PYTHON) tools/wifitest.py --accel $(ACCEL) --qemu '$(QEMU)' --esp '$(ESP_QEMU)' \
	    --ovmf-code '$(OVMF_CODE)' --ovmf-vars '$(OVMF_VARS)'

clean:
	rm -rf $(BUILD)