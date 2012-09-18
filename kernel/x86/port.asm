[BITS 32]

[global _ZN6Kernel4Port5Read8Et]
_ZN6Kernel4Port5Read8Et:
    xor eax, eax
    mov edx, [esp+4]
    in al, dx
    retn

[global _ZN6Kernel4Port6Read16Et]
_ZN6Kernel4Port6Read16Et:
    xor eax, eax
    mov edx, [esp+4]
    in ax, dx
    retn

[global _ZN6Kernel4Port6Read32Et]
_ZN6Kernel4Port6Read32Et:
    mov edx, [esp+4]
    in eax, dx
    retn
    
[global _ZN6Kernel4Port6Write8Eth]
_ZN6Kernel4Port6Write8Eth:
    mov edx, [esp+4]
    mov eax, [esp+8]
    out dx, al
    retn

[global _ZN6Kernel4Port7Write16Ett]
_ZN6Kernel4Port7Write16Ett:
    mov edx, [esp+4]
    mov eax, [esp+8]
    out dx, ax
    retn

[global _ZN6Kernel4Port7Write32Etj]
_ZN6Kernel4Port7Write32Etj:
    mov edx, [esp+4]
    mov eax, [esp+8]
    out dx, eax
    retn

[global _ZN6Kernel4Port4WaitEv]
_ZN6Kernel4Port4WaitEv:
    jmp IoWait1
IoWait1:
    jmp IoWait2
IoWait2:
    retn