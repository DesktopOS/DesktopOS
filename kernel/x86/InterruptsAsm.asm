[BITS 32]
[global GetInterruptStatus]
[global _ZN6Kernel10Interrupts7DisableEv]
[global _ZN6Kernel10Interrupts6EnableEv]
[extern _ZN6Kernel10Interrupts14m_disableCountE]

GetInterruptStatus:
	pushfd
	pop eax
	and eax, 200h
	shr eax, 9
	ret

_ZN6Kernel10Interrupts7DisableEv:
	cli
	inc dword [_ZN6Kernel10Interrupts14m_disableCountE]
	ret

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
