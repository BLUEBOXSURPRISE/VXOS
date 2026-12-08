; TaskBoard interrupt + system call entry.
;
; Every way into the kernel builds the same frame (struct regs in cpu.h):
; 15 registers, vector, error code, then rip/cs/rflags/rsp/ss. Exceptions
; without an error code get a 0 pushed so the layout never changes.
;
; Coming from ring 3 (a program), the first thing we do is load the
; kernel's page tables; going back to ring 3, the program's are reloaded
; at the last moment. Everything touched in between (this code, the GDT/
; IDT/TSS, the entry stack, the variables below) lives under 4 MiB, which
; every address space maps (see cpu.h).

extern isr_dispatch
extern syscall_dispatch

section .data
global kernel_cr3, user_cr3, entry_rsp0
kernel_cr3:  dq 0
user_cr3:    dq 0
entry_rsp0:  dq 0                    ; top of the ring-3 entry stack (= TSS rsp0)
sc_user_rsp: dq 0

%macro ISR_NOERR 1
isr_stub_%1:
    push qword 0                     ; no error code: keep the frame the same
    push qword %1
    jmp common_stub
%endmacro

%macro ISR_ERR 1
isr_stub_%1:
    push qword %1                    ; the CPU already pushed an error code
    jmp common_stub
%endmacro

%macro PUSH_REGS 0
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
%endmacro

%macro POP_REGS 0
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
%endmacro

FRAME_CS equ 15 * 8 + 16 + 8         ; offset of the saved cs from rsp

section .text
bits 64

%assign v 0
%rep 48
%if v == 8 || v == 10 || v == 11 || v == 12 || v == 13 || v == 14 || v == 17 || v == 21 || v == 29 || v == 30
    ISR_ERR v
%else
    ISR_NOERR v
%endif
%assign v v+1
%endrep

common_stub:
    PUSH_REGS
    test qword [rsp + FRAME_CS], 3
    jz .from_kernel
    mov rax, [rel kernel_cr3]        ; a program was running: kernel tables
    mov cr3, rax
.from_kernel:
    mov rdi, rsp
    cld
    call isr_dispatch
global isr_return
isr_return:
    test qword [rsp + FRAME_CS], 3
    jz .to_kernel
    mov rax, [rel user_cr3]          ; back to the program's tables
    mov cr3, rax
.to_kernel:
    POP_REGS
    add rsp, 16                      ; vector + error code
    iretq

; SYSCALL (the Linux way): rax = number, args in rdi rsi rdx r10 r8 r9.
; The CPU left the return rip in rcx and rflags in r11, and did NOT switch
; stacks: take the entry stack and build the usual frame on it.
global syscall_entry
syscall_entry:
    mov [rel sc_user_rsp], rsp
    mov rsp, [rel entry_rsp0]
    push qword 0x1B                  ; ss
    push qword [rel sc_user_rsp]     ; rsp
    push r11                         ; rflags
    push qword 0x23                  ; cs
    push rcx                         ; rip
    push qword 0                     ; error code
    push qword 0x80                  ; "vector": a system call
    PUSH_REGS
    mov rax, [rel kernel_cr3]
    mov cr3, rax
    mov rdi, rsp
    cld
    call syscall_dispatch
    jmp isr_return

; enter_user(const struct regs *r): start or resume a program
global enter_user
enter_user:
    mov rsp, [rel entry_rsp0]
    sub rsp, 22 * 8
    mov rsi, rdi
    mov rdi, rsp
    mov rcx, 22
    cld
    rep movsq
    jmp isr_return

; kctx_save(struct kctx *k): remember this spot (returns 0)
; kctx_restore(struct kctx *k, int v): jump back to it (it returns v)
global kctx_save
kctx_save:
    mov [rdi], rbx
    mov [rdi + 8], rbp
    mov [rdi + 16], r12
    mov [rdi + 24], r13
    mov [rdi + 32], r14
    mov [rdi + 40], r15
    lea rax, [rsp + 8]
    mov [rdi + 48], rax
    mov rax, [rsp]
    mov [rdi + 56], rax
    xor eax, eax
    ret

global kctx_restore
kctx_restore:
    mov rbx, [rdi]
    mov rbp, [rdi + 8]
    mov r12, [rdi + 16]
    mov r13, [rdi + 24]
    mov r14, [rdi + 32]
    mov r15, [rdi + 40]
    mov rsp, [rdi + 48]
    mov eax, esi
    jmp [rdi + 56]

section .data
global isr_stub_table
isr_stub_table:
%assign v 0
%rep 48
    dq isr_stub_ %+ v
%assign v v+1
%endrep
