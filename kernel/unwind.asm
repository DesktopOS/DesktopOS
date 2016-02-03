[global unw_getcontext]
unw_getcontext:
    mov [rdi], rax
    mov [rdi+8], rbx
    mov [rdi+16], rcx
    mov [rdi+24], rdx
    mov [rdi+32], rdi
    mov [rdi+40], rsi
    mov [rdi+48], rbp
    mov [rdi+56], rsp
    add qword [rdi+56], 8
    mov [rdi+64], r8
    mov [rdi+72], r9
    mov [rdi+80], r10
    mov [rdi+88], r11
    mov [rdi+96], r12
    mov [rdi+104], r13
    mov [rdi+112], r14
    mov [rdi+120], r15
    mov rsi, [rsp]
    mov [rdi+128], rsi
    xor eax, eax
    ret

[global _ZN9libunwind16Registers_x86_646jumptoEv]
_ZN9libunwind16Registers_x86_646jumptoEv:
    mov rax, [rdi+56]   ; copy new stack pointer
    sub rax, 16
    mov [rdi+56], rax
    mov rbx, [rdi+32]   ; store new rdi on new stack
    mov [rax], rbx
    mov rbx, [rdi+128]  ; store new rip on new stack
    mov [rax+8], rbx

    ; Restore all registers]
    mov rax, [rdi]
    mov rbx, [rdi+8]
    mov rcx, [rdi+16]
    mov rdx, [rdi+24]

    ; Restore rdi later
    mov rsi, [rdi+40]
    mov rbp, [rdi+48]

    ; Restore rsp later
    mov r8, [rdi+64]
    mov r9, [rdi+72]
    mov r10, [rdi+80]
    mov r11, [rdi+88]
    mov r12, [rdi+96]
    mov r13, [rdi+104]
    mov r14, [rdi+112]
    mov r15, [rdi+120]

    ; Skip rflags, cs, fs, and gs
    mov rsp, [rdi+56]
    pop rdi
    ret
