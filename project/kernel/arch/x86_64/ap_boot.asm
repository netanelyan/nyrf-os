; The first instructions of every CPU but the first (smp.c).
;
; A Startup IPI sets a CPU running in real mode at the start of a page below
; 1 MiB: smp.c copies everything from ap_trampoline to ap_trampoline_end to
; such a page, fills in the fields at the end, and points the IPI there. From
; real mode it goes to protected mode on a small GDT of its own, then, with
; PAE, the kernel's page tables and EFER.LME, into long mode, and on to
; ap_main() at the kernel's own address on a stack of its own.
;
; The page is identity-mapped while this runs. Nothing here refers to an
; absolute address assembled in: only offsets within the page, and the page's
; own address, which real mode finds in CS and smp.c writes where protected
; and long mode need it. The 32-bit code segment's base is the page itself,
; so its far jump can name an offset.

section .rodata

global ap_trampoline, ap_trampoline_end
global ap_tr_gdt, ap_tr_gdtr, ap_tr_lm_ptr, ap_tr_lm
global ap_tr_cr3, ap_tr_stack, ap_tr_entry, ap_tr_arg

bits 16
ap_trampoline:
    cli
    cld
    mov ax, cs
    mov ds, ax
    xor esi, esi
    mov si, ax
    shl esi, 4                          ; esi: the page, as a linear address

    lgdt [ap_tr_gdtr - ap_trampoline]
    mov eax, cr0
    or eax, 1                           ; PE
    mov cr0, eax
    jmp 0x08:(pm32 - ap_trampoline)

bits 32
pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov eax, cr4
    or eax, 1 << 5                      ; PAE
    mov cr4, eax
    mov eax, [esi + (ap_tr_cr3 - ap_trampoline)]
    mov cr3, eax                        ; the kernel's PML4, below 4 GiB
    mov ecx, 0xC0000080                 ; EFER
    rdmsr
    or eax, (1 << 8) | (1 << 11)        ; LME, and NXE: the page tables use NX
    wrmsr
    mov eax, cr0
    or eax, (1 << 31) | (1 << 16)       ; PG, and WP as the kernel has it
    mov cr0, eax
    jmp far [esi + (ap_tr_lm_ptr - ap_trampoline)]

bits 64
ap_tr_lm:
    mov rsp, [rsi + (ap_tr_stack - ap_trampoline)]
    mov rdi, [rsi + (ap_tr_arg - ap_trampoline)]
    mov rax, [rsi + (ap_tr_entry - ap_trampoline)]
    call rax                            ; ap_main(cpu): it never returns
.hang:
    hlt
    jmp .hang

; Every descriptor already marked accessed: loading one otherwise makes the
; CPU write that bit into the table, and once paging is on this page is read
; only - a page fault with no IDT to take it, so a triple fault. (QEMU's own
; CPU does not enforce it; hardware does.)
align 8
ap_tr_gdt:
    dq 0
    dq 0x00CF9B000000FFFF               ; 0x08: 32-bit code, its base the page (smp.c)
    dq 0x00CF93000000FFFF               ; 0x10: 32-bit data, flat
    dq 0x00AF9B000000FFFF               ; 0x18: 64-bit code
ap_tr_gdtr:
    dw 4 * 8 - 1
    dd 0                                ; the GDT's linear address (smp.c)
align 8
ap_tr_lm_ptr:
    dd 0                                ; ap_tr_lm's linear address (smp.c)
    dw 0x18
align 8
ap_tr_cr3:   dq 0
ap_tr_stack: dq 0
ap_tr_entry: dq 0
ap_tr_arg:   dq 0
ap_trampoline_end:
