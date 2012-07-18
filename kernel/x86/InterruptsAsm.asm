[BITS 32]
[global GetInterruptStatus]
[global _ZN6Kernel10Interrupts7DisableEv]
[global _ZN6Kernel10Interrupts6EnableEv]
[extern KeInterruptDisableCount]

GetInterruptStatus:
	pushfd
	pop eax
	and eax, 200h
	shr eax, 9
	ret

_ZN6Kernel10Interrupts7DisableEv:
	cli
	inc dword [KeInterruptDisableCount]
	ret

_ZN6Kernel10Interrupts6EnableEv:
	dec dword [KeInterruptDisableCount]
	cmp dword [KeInterruptDisableCount], 0
	jg _EnableInterrupts1
	mov eax, 1
    mov dword [KeInterruptDisableCount], 0
	sti
	ret
_EnableInterrupts1:
	xor eax, eax
	ret
