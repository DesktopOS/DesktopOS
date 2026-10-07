.intel_syntax noprefix
.text
.code64

# The registers a processor needs to carry on from a point in compiled code after losing power: the
# ones the calling convention preserves, the stack pointer, where to continue, and the flags. The
# layout is SleepContext in sleep.cpp, which checks these offsets.
#
# Saving returns zero. Restoring returns one from the same save, as longjmp does, on whatever stack
# the restoring processor was using; that stack is abandoned.

# bool saveSleepContext(SleepContext *context)
.global _ZN7desktop6kernel16saveSleepContextEPNS0_12SleepContextE
_ZN7desktop6kernel16saveSleepContextEPNS0_12SleepContextE:
    mov qword ptr [rdi+0], rbx
    mov qword ptr [rdi+8], rbp
    mov qword ptr [rdi+16], r12
    mov qword ptr [rdi+24], r13
    mov qword ptr [rdi+32], r14
    mov qword ptr [rdi+40], r15
    lea rax, [rsp+8]
    mov qword ptr [rdi+48], rax
    mov rax, qword ptr [rsp]
    mov qword ptr [rdi+56], rax
    pushfq
    pop rax
    mov qword ptr [rdi+64], rax
    xor eax, eax
    ret

# [[noreturn]] void restoreSleepContext(const SleepContext *context)
.global _ZN7desktop6kernel19restoreSleepContextEPKNS0_12SleepContextE
_ZN7desktop6kernel19restoreSleepContextEPKNS0_12SleepContextE:
    mov rbx, qword ptr [rdi+0]
    mov rbp, qword ptr [rdi+8]
    mov r12, qword ptr [rdi+16]
    mov r13, qword ptr [rdi+24]
    mov r14, qword ptr [rdi+32]
    mov r15, qword ptr [rdi+40]
    mov rsp, qword ptr [rdi+48]
    push qword ptr [rdi+64]
    popfq
    mov eax, 1
    jmp qword ptr [rdi+56]
