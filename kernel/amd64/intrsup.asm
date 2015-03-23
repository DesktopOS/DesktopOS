[BITS 64]

[global _ZN6Kernel10Interrupts7DisableEv]
_ZN6Kernel10Interrupts7DisableEv:
    pushfq
    pop rax
    and eax, 0x200
    shr eax, 9
    cli
    ret

[global _ZN6Kernel10Interrupts6EnableEv]
_ZN6Kernel10Interrupts6EnableEv:
    sti
    ret

[global _ZN6Kernel10Interrupts9GetStatusEv]
_ZN6Kernel10Interrupts9GetStatusEv:
    pushfq
    pop rax
    and eax, 0x200
    shr eax, 9
    ret
