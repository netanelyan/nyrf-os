; fault_catch: where a kernel task goes back to after a CPU fault (catch.h).
;
; setjmp's half of the pair: the registers System V says a call keeps, and
; where this call returns to. The other half is not code here - idt.c puts
; these back into the faulting task's interrupt frame, rax = 1, and its
; iretq lands just after the call, as if fault_catch had returned again.

bits 64

section .text

global fault_catch

; int fault_catch(fault_catch_t *c)    c in RDI; the offsets are catch.h's
fault_catch:
    mov [rdi + 0],  rbx
    mov [rdi + 8],  rbp
    mov [rdi + 16], r12
    mov [rdi + 24], r13
    mov [rdi + 32], r14
    mov [rdi + 40], r15
    lea rax, [rsp + 8]          ; the caller's RSP once this has returned
    mov [rdi + 48], rax
    mov rax, [rsp]              ; and where it returns to
    mov [rdi + 56], rax
    xor eax, eax                ; 0: called, not come back to
    ret
