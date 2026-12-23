; Interrupt entry stubs: one per vector, all 256 of them. Vectors 0..31 are
; CPU exceptions and end in exception_dispatch; 32..255 are interrupts, end in
; irq_dispatch, and are where the scheduler switches tasks.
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
; The error code inconsistency. Eight vectors - 8, 10, 11, 12, 13, 14, 17 and
; 21 - make the CPU push a 64-bit error code after the interrupt frame; the
; rest do not. That is not a rule with a reason so much as an accident of which
; faults happened to need extra information when each was introduced, frozen
; into the architecture forever. It means two different stack layouts arrive at
; the same handler, so the no-error stubs push a dummy zero in the CPU's place.
; After that one push, every vector looks the same from C's point of view, and
; exception_dispatch needs no special cases at all.
;
; Every stub then pushes its own vector number, because once control reaches
; shared code there is no register or stack word that says which vector fired.
; That is also why vectors 0..31 get 32 nearly identical stubs instead of one:
; the vector number has to be baked in by the only thing that knows it, which
; is the entry point itself.

bits 64

section .text

; kernel/arch/x86_64/idt.c
extern exception_dispatch
extern irq_dispatch

; -- the two stub shapes ----------------------------------------------------
;
; The push of the vector is deliberately last, so that it ends up adjacent to
; the error code and the pair reads as two consecutive fields in
; interrupt_frame_t. See idt.h for the full layout.

%macro ISR_NOERRCODE 1
global isr%1
isr%1:
    push 0                      ; dummy error code, standing in for the CPU's
    push %1                     ; vector number
    jmp isr_common
%endmacro

%macro ISR_ERRCODE 1
global isr%1
isr%1:
    ; no dummy here: the CPU has already pushed a real error code
    push %1                     ; vector number
    jmp isr_common
%endmacro

ISR_NOERRCODE 0                 ; #DE  divide by zero
ISR_NOERRCODE 1                 ; #DB  debug
ISR_NOERRCODE 2                 ;      non-maskable interrupt
ISR_NOERRCODE 3                 ; #BP  breakpoint
ISR_NOERRCODE 4                 ; #OF  overflow
ISR_NOERRCODE 5                 ; #BR  bound range exceeded
ISR_NOERRCODE 6                 ; #UD  invalid opcode
ISR_NOERRCODE 7                 ; #NM  device not available
ISR_ERRCODE   8                 ; #DF  double fault
ISR_NOERRCODE 9                 ;      coprocessor segment overrun (obsolete)
ISR_ERRCODE   10                ; #TS  invalid TSS
ISR_ERRCODE   11                ; #NP  segment not present
ISR_ERRCODE   12                ; #SS  stack-segment fault
ISR_ERRCODE   13                ; #GP  general protection fault
ISR_ERRCODE   14                ; #PF  page fault
ISR_NOERRCODE 15                ;      reserved
ISR_NOERRCODE 16                ; #MF  x87 floating-point
ISR_ERRCODE   17                ; #AC  alignment check
ISR_NOERRCODE 18                ; #MC  machine check
ISR_NOERRCODE 19                ; #XM  SIMD floating-point
ISR_NOERRCODE 20                ; #VE  virtualisation
ISR_ERRCODE   21                ; #CP  control protection
ISR_NOERRCODE 22                ;      reserved
ISR_NOERRCODE 23                ;      reserved
ISR_NOERRCODE 24                ;      reserved
ISR_NOERRCODE 25                ;      reserved
ISR_NOERRCODE 26                ;      reserved
ISR_NOERRCODE 27                ;      reserved
ISR_NOERRCODE 28                ; #HV  hypervisor injection
ISR_NOERRCODE 29                ; #VC  VMM communication
ISR_NOERRCODE 30                ; #SX  security exception
ISR_NOERRCODE 31                ;      reserved

; Vectors 32..255: hardware and software interrupts. None of them carries a
; CPU error code, so every one is the no-error shape, generated rather than
; written out 224 times. %[v] splices the current value of v into the label,
; giving irq32, irq33, ... irq255.
;
; Unlike the exceptions above, these used to share one stub that could not
; tell which vector it was. Now that interrupts are dispatched to registered
; handlers, the vector number is the whole point, so each gets its own.
%assign v 32
%rep 224
irq%[v]:
    push 0                      ; dummy error code
    push v                      ; vector number
    jmp irq_common
%assign v v+1
%endrep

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
; without an explicit adjustment. Nothing here uses SSE, so this is hygiene
; rather than a crash waiting to happen - but it costs nothing to be right.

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
    ; faulting code had it, and System V requires DF clear on entry to a C
    ; function. entry.asm clears it once at boot, so in practice it is already
    ; clear - but "in practice" is not the same as guaranteed, and a string
    ; instruction running backwards inside the handler would be a miserable
    ; thing to debug.
    cld

    ; The frame we just built *is* the argument. RSP is its lowest address,
    ; which is the address of its first field.
    mov rdi, rsp
    call exception_dispatch

    ; exception_dispatch never returns. If it somehow did, stop here rather
    ; than unwinding and iret-ing back to the faulting instruction, which
    ; would fault again immediately and loop forever.
.hang:
    cli
    hlt
    jmp .hang

; -- the interrupt path, and the context switch -----------------------------
;
; Identical to isr_common on the way in, so the frame is the same
; interrupt_frame_t. The difference is that this one returns - and what it
; returns *to* is decided in C.
;
; irq_dispatch hands back a frame pointer in RAX. Most of the time it is the
; one it was given, and the pops below unwind exactly what the pushes built.
; When the scheduler has decided to switch, it is a different task's frame:
; the one that task left on its own stack the last time it was interrupted.
; Loading it into RSP is the switch. Everything after that line - fifteen
; pops, two discards and an iretq - restores that other task's registers,
; its RIP, its RFLAGS and its own stack pointer, as if it had never stopped.
;
; So a context switch here is one mov. There is no separate switch routine
; and no second register-saving convention to keep in step with this one:
; every task that is not running is, by construction, sitting inside an
; interrupt frame, and every frame is resumed by this same code. That holds
; for new tasks too, whose first frame sched_spawn fakes by hand.
;
; The interrupted task's own frame is left where it was built, on its stack,
; and the scheduler keeps a pointer to it. That is why each task needs a
; stack of its own: its saved state lives there.

irq_common:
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

    cld                         ; see isr_common

    ; RSP is 16-byte aligned here for the same reason as in isr_common.
    mov rdi, rsp
    call irq_dispatch

    mov rsp, rax                ; the frame to resume - possibly another task's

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

    add rsp, 16                 ; drop the vector and the error code
    iretq                       ; RIP, CS, RFLAGS, RSP, SS - all five, always

; The table idt.c fills gates 32..255 from, in vector order.
;
; Exported as an array rather than as 224 extern declarations in C, which is
; how the 32 exception stubs are handled. Those are few enough to read
; against the vector numbers; these are generated and identical, and the
; ordering is guaranteed by the same %rep that generated them.
section .rodata
align 8
global irq_stub_table
irq_stub_table:
%assign v 32
%rep 224
    dq irq%[v]
%assign v v+1
%endrep

; Tells the linker the stack need not be executable. Without it ld warns on
; every build.
section .note.GNU-stack noalloc noexec nowrite progbits
