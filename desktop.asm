BITS 16

start:
	mov	ah,0eh
	xor	bh,bh
	mov	al,'a'
	int	10h
thend:	jmp	thend
