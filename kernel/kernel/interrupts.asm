[BITS 32]
[global GetInterruptStatus]
[global DisableInterrupts]
[global EnableInterrupts]
[extern KeInterruptDisableCount]

GetInterruptStatus:
	pushfd
	pop eax
	and eax, 200h
	shr eax, 9
	ret

DisableInterrupts:
	cli
	inc dword [KeInterruptDisableCount]
	ret

EnableInterrupts:
	dec dword [KeInterruptDisableCount]
	cmp dword [KeInterruptDisableCount], 0
	jg _EnableInterrupts1
	mov eax, 1
	sti
	ret
_EnableInterrupts1:
	xor eax, eax
	ret
