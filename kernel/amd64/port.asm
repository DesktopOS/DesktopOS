[global _ZN6Kernel4Port5Read8Et]
_ZN6Kernel4Port5Read8Et:
    xor eax, eax
    mov edx, edi
    in al, dx
    ret

[global _ZN6Kernel4Port6Read16Et]
_ZN6Kernel4Port6Read16Et:
    xor eax, eax
    mov edx, edi
    in ax, dx
    ret

[global _ZN6Kernel4Port6Read32Et]
_ZN6Kernel4Port6Read32Et:
    mov edx, edi
    in eax, dx
    ret
    
[global _ZN6Kernel4Port6Write8Eth]
_ZN6Kernel4Port6Write8Eth:
    mov edx, edi
    mov eax, esi
    out dx, al
    ret

[global _ZN6Kernel4Port7Write16Ett]
_ZN6Kernel4Port7Write16Ett:
    mov edx, edi
    mov eax, esi
    out dx, ax
    ret

[global _ZN6Kernel4Port7Write32Etj]
_ZN6Kernel4Port7Write32Etj:
    mov edx, edi
    mov eax, esi
    out dx, eax
    ret

[global _ZN6Kernel4Port4WaitEv]
_ZN6Kernel4Port4WaitEv:
    jmp IoWait1
IoWait1:
    jmp IoWait2
IoWait2:
    ret