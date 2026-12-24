; hello.asm: a program in assembly, for nyrf.
;
;   as hello.asm && ./hello
;
; nyrf's system calls are int 0x80: the call's number in rax, its
; arguments in rdi, rsi and rdx (include/kernel/proc.h) - 1 is write and
; 0 is exit. A program starts at _start, with argc at [rsp] and the
; pointers of argv after it.

section .rodata
greeting:   db "Hello from assembly! I was given ", 0
plural:     db " arguments:", 10, 0
newline:    db 10

section .bss
digits:     resb 20

section .text
global _start

_start:
    mov     r12, [rsp]          ; argc
    lea     r13, [rsp + 8]      ; argv
    lea     rdi, [rel greeting]
    call    print
    mov     rax, r12
    dec     rax                 ; without the program's own name
    call    print_number
    lea     rdi, [rel plural]
    call    print
    mov     rbx, 1              ; each argument on a line of its own
.next:
    cmp     rbx, r12
    jge     .done
    mov     rdi, [r13 + rbx*8]
    call    print
    mov     eax, 1              ; write(1, "\n", 1)
    mov     edi, 1
    lea     rsi, [rel newline]
    mov     edx, 1
    int     0x80
    inc     rbx
    jmp     .next
.done:
    xor     edi, edi            ; exit(0)
    xor     eax, eax
    int     0x80

; print: the string at rdi, up to its 0
print:
    mov     rsi, rdi
    xor     edx, edx
.count:
    cmp     byte [rsi + rdx], 0
    je      .write
    inc     rdx
    jmp     .count
.write:
    mov     eax, 1
    mov     edi, 1
    int     0x80
    ret

; print_number: rax, in decimal
print_number:
    lea     rsi, [rel digits + 20]
    mov     rcx, 10
.digit:
    xor     edx, edx
    div     rcx                 ; rax / 10, the remainder in rdx
    add     dl, '0'
    dec     rsi
    mov     [rsi], dl
    test    rax, rax
    jnz     .digit
    lea     rdx, [rel digits + 20]
    sub     rdx, rsi            ; how many
    mov     eax, 1
    mov     edi, 1
    int     0x80
    ret
