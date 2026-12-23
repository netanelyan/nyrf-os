; Into ring 3, for the first time: an interrupt frame made by hand, and iretq.
;
;   void enter_user(uint64_t rip, uint64_t rsp)
;
; The registers are cleared first, so the program starts with nothing of the
; kernel's in them. Interrupts come on with the iretq (RFLAGS.IF in the frame).

bits 64
section .text

global enter_user
enter_user:
    cli
    push qword 0x1B          ; SS: user data, RPL 3
    push rsi                 ; RSP
    push qword 0x202         ; RFLAGS: IF, and the bit that is always 1
    push qword 0x23          ; CS: user code, RPL 3
    push rdi                 ; RIP
    mov ax, 0x1B
    mov ds, ax
    mov es, ax
    xor eax, eax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    xor r8d, r8d
    xor r9d, r9d
    xor r10d, r10d
    xor r11d, r11d
    xor r12d, r12d
    xor r13d, r13d
    xor r14d, r14d
    xor r15d, r15d
    iretq
