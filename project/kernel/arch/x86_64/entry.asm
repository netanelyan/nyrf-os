; nyrf OS kernel entry point.
;
; The bootloader jumps here with a boot_info_t pointer already in RDI, using
; the System V convention. This stub has two jobs, and both have to be done in
; assembly:
;
;   1. Get into the higher half. The kernel is linked at 0xFFFFFFFF80100000
;      but loaded at physical 0x100000, and the firmware's page tables map
;      only the identity. Nothing linked high can run until something maps it,
;      and that something has to run low - so it is this file, sitting in the
;      .boot region whose link address is its physical address.
;
;   2. Give the kernel a stack of its own. A C function needs a working stack
;      before its first instruction, so whatever establishes that stack
;      cannot itself be one. The firmware's stack is in memory the kernel is
;      free to reclaim.
;
; The bootstrap tables built here are deliberately crude - 2 MiB pages, no
; permissions, three windows onto the same first 4 GiB - and short-lived:
; kernel/mm/vmm.c replaces them within the first few milliseconds with the
; real tables. Their only job is to make that C code reachable.
;
;   PML4[0]    -> identity 0..4 GiB   so the instruction after mov cr3 still
;                                     has a mapping: we are running low
;   PML4[256]  -> 0xFFFF800000000000  the direct map, so the C code can reach
;                                     physical memory before vmm_init()
;   PML4[511]  -> 0xFFFFFFFF80000000  the kernel's link address, first 1 GiB
;
; The CPU is already in 64-bit long mode when we arrive: UEFI firmware enters
; its applications that way, so there is none of the real-mode-to-protected-
; to-long-mode ceremony a BIOS bootloader would need here. Paging is on too,
; with 4-level tables, which is why loading CR3 with a PML4 is all it takes.
bits 64

; Must match include/kernel/vmm.h and kernel/link.ld.
KERNEL_VMA_OFFSET equ 0xFFFFFFFF80000000

PTE_PRESENT equ 1 << 0
PTE_WRITE   equ 1 << 1
PTE_HUGE    equ 1 << 7

; Its own section so the linker script can put it first: _start then sits at
; exactly 0x100000, which makes the "is RIP even in the kernel?" check of
; milestone M5 a single glance in GDB.
;
; The flags spell out what would otherwise be inferred from the section name:
; progbits = occupies space in the file, alloc = gets loaded into memory,
; exec = executable, nowrite = read-only. NASM will not guess these for a
; custom section name, so they have to be stated.
section .text.entry progbits alloc exec nowrite align=16

; global exports _start so the linker script's ENTRY() can find it; extern
; declares kernel_main as somebody else's symbol, resolved at link time.
global _start
extern kernel_main

_start:
    cli                         ; no IDT yet, so no interrupt may fire
    cld                         ; System V requires DF clear on entry to C

    ; RDI carries boot_info_t* and must survive to kernel_main, so the table
    ; building below uses only RAX, RCX, RDX, RSI and R8.
    ;
    ; Every lea here is RIP-relative to a .boot.bss symbol. Both this code and
    ; those tables are linked at their physical address, so the result *is* the
    ; physical address the page table entries need.

    ; Four page directories, 2048 entries of 2 MiB: physical 0..4 GiB.
    lea rsi, [rel boot_pd]
    xor rcx, rcx
.fill_pd:
    mov rax, rcx
    shl rax, 21                 ; entry n maps n * 2 MiB
    or  rax, PTE_PRESENT | PTE_WRITE | PTE_HUGE
    mov [rsi + rcx * 8], rax
    inc rcx
    cmp rcx, 4 * 512
    jne .fill_pd

    ; The low PDPT points its first four entries at those directories.
    lea rdx, [rel boot_pdpt]
    xor rcx, rcx
.fill_pdpt:
    mov rax, rcx
    shl rax, 12                 ; directory n is 4 KiB after directory n-1
    add rax, rsi
    or  rax, PTE_PRESENT | PTE_WRITE
    mov [rdx + rcx * 8], rax
    inc rcx
    cmp rcx, 4
    jne .fill_pdpt

    ; The high PDPT: entry 510 is 0xFFFFFFFF80000000, and maps the first GiB
    ; through the first directory. That covers the kernel at 1 MiB with
    ; nearly a gigabyte to spare.
    lea r8, [rel boot_pdpt_high]
    mov rax, rsi
    or  rax, PTE_PRESENT | PTE_WRITE
    mov [r8 + 510 * 8], rax

    ; And the PML4 linking the three windows in.
    lea rsi, [rel boot_pml4]
    mov rax, rdx
    or  rax, PTE_PRESENT | PTE_WRITE
    mov [rsi + 0 * 8], rax      ; identity
    mov [rsi + 256 * 8], rax    ; direct map, same PDPT
    mov rax, r8
    or  rax, PTE_PRESENT | PTE_WRITE
    mov [rsi + 511 * 8], rax    ; kernel

    ; From here every address means what our tables say. The next instruction
    ; is fetched from 0x10xxxx, which the identity window still maps.
    mov cr3, rsi

    ; An absolute jump. A rel jump cannot reach: the target is ~2^64 - 2 GiB
    ; away, far beyond a 32-bit displacement. mov with a 64-bit immediate is
    ; the one way to name a high address from low code.
    mov rax, higher_half
    jmp rax

; Back in the normal .text section, linked high. From here on the kernel never
; again executes at a low address.
section .text

higher_half:
    ; Switch off the firmware's stack and onto our own, before anything is
    ; pushed. Note it points at stack_top, not stack_bottom: x86 stacks grow
    ; downwards, so the top of the reserved block is the *empty* end.
    lea rsp, [rel stack_top]
    xor rbp, rbp                ; terminate the frame chain for the debugger

    ; RDI has been carried untouched all the way from the bootloader's call.
    ; It is still a physical address; kernel_main moves it into the direct
    ; map before using it.
    call kernel_main

.hang:                          ; kernel_main is not supposed to return
    hlt
    jmp .hang                   ; hlt resumes on NMI, so loop around it

; The bootstrap tables, 28 KiB of them. nobits: zero in the file, zeroed in
; memory by boot/elf.c. Page aligned because the CPU requires every table to
; be.
section .boot.bss nobits alloc noexec write align=4096
boot_pml4:      resb 4096
boot_pdpt:      resb 4096
boot_pdpt_high: resb 4096
boot_pd:        resb 4 * 4096

; .bss rather than .data: the stack has no initial contents worth storing, and
; putting it here costs nothing in the kernel image. It is the reason the
; kernel's PT_LOAD segment has memsz > filesz, and therefore the reason
; boot/elf.c has to zero-fill the tail.
section .bss
align 16                        ; System V wants RSP 16-byte aligned at a call
stack_bottom:
    resb 16 * 1024              ; 16 KiB is plenty for a kernel that only draws
stack_top:

; Tells the linker the stack need not be executable. Without it ld warns on
; every build.
section .note.GNU-stack noalloc noexec nowrite progbits
