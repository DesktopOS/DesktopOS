[bits 64]
[global GetInterruptStatus]
[global DisableInterrupts]
[global EnableInterrupts]
[extern KeInterruptDisableCount]

GetInterruptStatus:
	pushfq
	pop rax
	and rax, 200h
	shr rax, 9
	ret

DisableInterrupts:
	cli
	;inc qword [KeInterruptDisableCount]
	ret

EnableInterrupts:
	;dec qword [KeInterruptDisableCount]
	;cmp qword [KeInterruptDisableCount], 0
	jg _EnableInterrupts1
	mov rax, 1
	sti
	ret
_EnableInterrupts1:
	xor rax, rax
	ret
