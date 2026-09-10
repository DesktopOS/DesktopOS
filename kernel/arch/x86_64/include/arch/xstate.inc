# Shared by the bootstrap and application processors before entering compiled code.
.macro require_v3
    mov eax, 0
    cpuid
    cmp eax, 0xd
    jb .Lunsupported\@
    mov eax, 1
    cpuid
    # SSE3, SSSE3, FMA, CX16, SSE4.1/2, MOVBE, POPCNT, XSAVE, AVX, and F16C.
    and ecx, (1<<0)|(1<<9)|(1<<12)|(1<<13)|(1<<19)|(1<<20)|(1<<22)|(1<<23)|(1<<26)|(1<<28)|(1<<29)
    cmp ecx, (1<<0)|(1<<9)|(1<<12)|(1<<13)|(1<<19)|(1<<20)|(1<<22)|(1<<23)|(1<<26)|(1<<28)|(1<<29)
    jne .Lunsupported\@
    mov eax, 7
    xor ecx, ecx
    cpuid
    # BMI1, AVX2, and BMI2.
    and ebx, (1<<3)|(1<<5)|(1<<8)
    cmp ebx, (1<<3)|(1<<5)|(1<<8)
    jne .Lunsupported\@
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .Lunsupported\@
    mov eax, 0x80000001
    cpuid
    # LAHF/SAHF in long mode and LZCNT.
    and ecx, (1<<0)|(1<<5)
    cmp ecx, (1<<0)|(1<<5)
    jne .Lunsupported\@
    mov eax, 0xd
    xor ecx, ecx
    cpuid
    and eax, 7
    cmp eax, 7
    jne .Lunsupported\@
    mov eax, 0xd
    mov ecx, 2
    cpuid
    cmp eax, 256
    jne .Lunsupported\@
    cmp ebx, 576
    jne .Lunsupported\@
    jmp .Lsupported\@
.Lunsupported\@:
    # No stack, descriptor table, or compiled runtime is required to report this failure.
.irp character, 67,80,85,32,114,101,113,117,105,114,101,115,32,120,56,54,45,54,52,45,118,51,10
    mov al, \character
    out 0xe9, al
.endr
    cli
.Lhalt\@:
    hlt
    jmp .Lhalt\@
.Lsupported\@:
.endm

# CR4.OSXSAVE must be set. Only these three state components fit FpuState.
.macro enable_xstate
    xor ecx, ecx
    mov eax, 7
    xor edx, edx
    xsetbv
.endm
