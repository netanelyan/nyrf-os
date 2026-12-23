; Interrupt entry stubs, one per vector, all 256 of them.
;
; Why this cannot be C. A handler entered by the CPU is not a function call:
; nothing has saved the caller's registers, the return is iret rather than ret,
; and on some vectors there is an extra word on the stack that on others is not
; there. A C function's prologue would clobber registers before we ever got to
; look at them, and C has no way to say "the stack already holds a frame in
; this exact shape". So the job of this file is to turn an interrupt into
; something that *is* a normal C call: save every register, make the two stack
; shapes identical, and hand the result over as one pointer.
;
; The error code inconsistency. Ten vectors - 8, 10, 11, 12, 13, 14, 17, 21, 29
; and 30 - make the CPU push a 64-bit error code after the interrupt frame; the
; rest do not. That is not a rule with a reason so much as an accident of which
; faults happened to need extra information when each was introduced, frozen
; into the architecture forever. It means two different stack layouts arrive at
; the same handler, so the no-error stubs push a dummy zero in the CPU's place.
; After that one push, every vector looks the same from C's point of view.
;
; Every stub then pushes its own vector number, because once control reaches
; shared code there is no register or stack word that says which vector fired.
; That is why there are 256 nearly identical stubs instead of one: the vector
; number has to be baked in by the only thing that knows it, which is the
; entry point itself. Until the APIC step vectors 32-255 shared a single stub
; that could not tell them apart; a hardware interrupt has to know which line
; it came from, so they now have one each like the exceptions.
;
; The return path. A handler registered with idt_register_handler() returns,
; and then so does this: the registers are restored in reverse, the vector and
; error code are dropped, and iretq resumes the interrupted code exactly where
; it was. That is the path every timer tick takes, and where one task is
; exchanged for another: see isr_common.

bits 64

section .text

; kernel/arch/x86_64/idt.c
extern interrupt_dispatch
extern sched_after_switch

; -- the two stub shapes ----------------------------------------------------
;
; A no-error stub pushes a dummy 0 and then its vector; an error-code stub
; pushes only its vector, because the CPU has already pushed a real error
; code. The push of the vector is deliberately last, so that it ends up
; adjacent to the error code and the pair reads as two consecutive fields in
; interrupt_frame_t. See idt.h for the full layout.
;
; Generated rather than written out: 256 stubs by hand is 256 chances for a
; typo, and the only thing that varies is whether the CPU pushes an error
; code. %[v] pastes the current value of v into the label, so the loop emits
; isr0, isr1, ... isr255.

%assign v 0
%rep 256
isr%[v]:
  %if v == 8 || v == 10 || v == 11 || v == 12 || v == 13 || v == 14 || v == 17 || v == 21 || v == 29 || v == 30
    ; no dummy here: the CPU has already pushed a real error code
  %else
    push 0                      ; dummy error code, standing in for the CPU's
  %endif
    push v                      ; vector number
    jmp isr_common
  %assign v v + 1
%endrep

; The addresses of all 256 stubs, in vector order, for idt.c to load into the
; gates. In .rodata because nothing ever writes it.
section .rodata
global isr_stub_table
isr_stub_table:
%assign v 0
%rep 256
    dq isr%[v]
  %assign v v + 1
%endrep

section .text

; -- the common path --------------------------------------------------------
;
; On entry the stack holds, from higher addresses down: the CPU's frame (SS,
; RSP, RFLAGS, CS, RIP), the error code, and the vector. Pushing the fifteen
; general-purpose registers below that completes exactly the layout
; interrupt_frame_t describes - which is why they are pushed in reverse field
; order, RAX first so it lands highest and R15 last so it lands lowest.
;
; RSP is 16-byte aligned at the call. The CPU aligns the stack before pushing
; its frame, and the frame plus error code plus vector plus fifteen registers
; comes to a multiple of 16 either way, so the System V requirement is met
; without an explicit adjustment.

isr_common:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    ; An interrupt gate clears IF and TF, but it leaves DF exactly as the
    ; interrupted code had it, and System V requires DF clear on entry to a C
    ; function. A string instruction running backwards inside a handler would
    ; be a miserable thing to debug.
    cld

    ; The frame we just built *is* the argument. RSP is its lowest address,
    ; which is the address of its first field.
    mov rdi, rsp
    call interrupt_dispatch

    ; It returns the frame to resume. Usually that is the one we passed in,
    ; and this changes nothing. When the scheduler picked another task it is
    ; the frame on *that* task's stack, and this one instruction is the whole
    ; context switch: everything below restores from wherever RSP points.
    mov rsp, rax

    ; Now off the old task's stack, so another CPU may have it (smp.h): a
    ; task this CPU gave up is passed on here, and not a moment sooner. The
    ; registers it clobbers are all about to be restored from the frame.
    call sched_after_switch

    ; interrupt_dispatch returned, so a registered handler dealt with this
    ; vector. Undo the pushes in exact reverse, drop the vector and error
    ; code, and return to the interrupted code. An unhandled exception never
    ; gets here - interrupt_dispatch halts instead.
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16                 ; vector and error code
    iretq

; Tells the linker the stack need not be executable. Without it ld warns on
; every build.
section .note.GNU-stack noalloc noexec nowrite progbits
