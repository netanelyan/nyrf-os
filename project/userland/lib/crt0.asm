; Where a program starts: argc and argv from the stack the kernel built
; (include/kernel/proc.h), into main, and main's answer into exit.

bits 64
section .text

global _start
extern main
extern exit

_start:
    mov rdi, [rsp]          ; argc
    lea rsi, [rsp + 8]      ; argv
    and rsp, -16
    call main
    mov edi, eax
    call exit
.never:
    jmp .never
