[BITS 32]
[global IoGetInterruptStatus]
[global IoSetInterruptStatus]

IoGetInterruptStatus:
	pushfd
	pop eax
	and eax, 200h
	ret

IoSetInterruptStatus:
	mov eax, [esp+4]
	cmp eax, 0
	je _interrupts1
	sti
	ret
_interrupts1:
	cli
	ret
	