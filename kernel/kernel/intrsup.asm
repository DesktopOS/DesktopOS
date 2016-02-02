[BITS 64]

[global _ZN4Muon6Kernel17DisableInterruptsEv]
_ZN4Muon6Kernel17DisableInterruptsEv:
    pushfq
    pop rax
    and eax, 0x200
    shr eax, 9
    cli
    ret

[global _ZN4Muon6Kernel16EnableInterruptsEv]
_ZN4Muon6Kernel16EnableInterruptsEv:
    sti
    ret

[global _ZN4Muon10Interrupts9GetStatusEv]
_ZN4Muon10Interrupts9GetStatusEv:
    pushfq
    pop rax
    and eax, 0x200
    shr eax, 9
    ret
