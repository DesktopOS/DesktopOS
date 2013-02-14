[BITS 32]

[global _ZN6Kernel10Interrupts7DisableEv]
[extern _ZN6Kernel10Interrupts14m_disableCountE]
_ZN6Kernel10Interrupts7DisableEv:
    cli
    inc dword [_ZN6Kernel10Interrupts14m_disableCountE]
    ret

[global _ZN6Kernel10Interrupts6EnableEv]
_ZN6Kernel10Interrupts6EnableEv:
    dec dword [_ZN6Kernel10Interrupts14m_disableCountE]
    cmp dword [_ZN6Kernel10Interrupts14m_disableCountE], 0
    jg _EnableInterrupts1
    mov eax, 1
    mov dword [_ZN6Kernel10Interrupts14m_disableCountE], 0
    sti
    ret
_EnableInterrupts1:
    xor eax, eax
    ret

[global _ZN6Kernel10Interrupts9GetStatusEv]
_ZN6Kernel10Interrupts9GetStatusEv:
    pushfd
    pop eax
    and eax, 0x200
    shr eax, 9
    ret