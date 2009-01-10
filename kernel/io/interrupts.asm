[BITS 32]
[global GetInterruptStatus]
[global SetInterruptStatus]

GetInterruptStatus:
	pushfd
	pop eax
	and eax, 200h
	ret

SetInterruptStatus:
	mov eax, [esp+4]
	cmp eax, 0
	je _interrupts1
	sti
	ret
_interrupts1:
	cli
	ret

