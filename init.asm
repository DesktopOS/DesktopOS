	;; Desktop Kernel Init
	;; Version 1.00 build 20001202
	;; Copyright (C) 1996-2000 Andrew Harper

BITS 16
start:
	;; First, we will set the Page Driectory. We start at 0x0.
	;; ALERT: This is a quick -n- dirty paging system. It will allow 64mb of RAM
	;; to be mapped. VM IS NOT SUPPORTED (yet). If your system has < 64mb RAM,
	;; DO NOT RUN THIS CODE! This will be fixed at a later date (once we start using
	;; the HD).
	xor	di,di
	mov	es,di
	mov	cx,8
	xor	bx,bx
	
setpdk:	mov	ax,83h		; Present, R/W, and 4mb are set
	stosw
	xchg	ax,bx
	stosw
	add	ax,40h
	xchg	ax,bx
	loop	setpdk
	
	mov	cx,8
	
setpdu:	mov	ax,87h		; 4mb, R/W, U/S, and Present are set
	stosw
	xchg	ax,bx
	stosw
	add	ax,40h
	xchg	ax,bx
	loop	setpdu		; We've now mapped 64mb memory. (32 kernel/32 user)

	mov	cx,1008		; Fill in the rest of the entries.
	xor	ax,ax
	
setpdn:	stosw			; NULL
	stosw
	loop	setpdn

	;; Just in case anyone has lost track, the GDT will be starting at 0x1000
	mov	cx,1024
rep	stosw

	;; We will now set some GDT values, making sure to skip the first, of course.
	mov	di,1008h
	mov	ax,0ffffh	; Descriptor #1 (Supervisor Code)
	stosw
	xor	ax,ax		; Limit:	4 GB
	stosw			; Base:		0x0
	mov	ax,9200h	; Access:	Read/Write
	stosw			; Type:		Data
	mov	ax,0cfh		; Ring:		0
	stosw

	mov	ax,0ffffh	; Descriptor #2 (Supervisor Data)
	stosw
	xor	ax,ax		; Limit:	4 GB
	stosw			; Base:		0x0
	mov	ax,9800h	; Access:	Execute
	stosw			; Type:		Code
	mov	ax,0cfh		; Ring:		0
	stosw

	mov	ax,0ffffh	; Descriptor #3 (User Code)
	stosw
	xor	ax,ax		; Limit:	4 GB
	stosw			; Base:		0x0
	mov	ax,0f200h	; Access:	Read/Write
	stosw			; Type:		Data
	mov	ax,0cfh		; Ring:		3
	stosw

	mov	ax,0ffffh	; Descriptor #4 (User Data)
	stosw
	xor	ax,ax		; Limit:	4 GB
	stosw			; Base:		0x0
	mov	ax,0f800h	; Access:	Execute
	stosw			; Type:		Code
	mov	ax,0cfh		; Ring:		3
	stosw

	mov	ax,68h		; Decriptor #5 (Task 0:	System)
	stosw
	mov	ax,1800h	; Limit:	104 bytes
	stosw			; Base:		0x1800
	mov	ax,0e900h	; Type:		TSS
	stosw			; Ring:		0
	xor	ax,ax
	stosw
	
	mov	ax,1800h	; Set up a scratch area for our GDTR info.
	mov	bp,ax
	mov	ax,800h		; Limit:	2048 bytes
	mov	[bp],ax
	mov	ax,1000h	; Base addr:	0x1000
	mov	[bp+2],ax
	xor	ax,ax
	mov	[bp+4],ax
	db	66h
	lgdt	[bp]		; Our GDTR is loaded.
			
	;; "On the 2nd day, He created the GDT. And It was Bad. So He tried to fix It.
	;; And It was Worse. Then, spake he, "Ah, to Hell with It". And It was Done.
	;;						-Desktop 1:46-51
	;; Now starts a Local Descriptor Table. I take that back. Screw the LDT. >:)

	;; Engage Protected Mode!!!
	xor	eax,eax
	mov	cr3,eax		; PDT starts at 0x0
	mov	eax,80000001h	; Protected mode and paging
	mov	cr0,eax		; !Nosotros somos en el Modo de Proteccion!
	jmp	clr_prefetch

BITS	32			; Yay! 32-bits!

clr_prefetch:
	;; Next on our to-do list: create a TSS.
	mov	eax,1800h
	mov	edi,eax
	xor	eax,eax
	stosd
	mov	eax,100000h
	stosd
	mov	eax,10h
	stosd
	mov	eax,100000h
	stosd
	mov	eax,10h
	stosd
	mov	eax,100000h
	stosd
	mov	eax,10h
	stosd
	xor	eax,eax
	mov	ecx,19
rep	stosd

	mov	eax,10h
	ltr	ax

	jmp	8:StartKernel

StartKernel:
	;; If everything worked, we are in Task 0 now. Lets print
	;; an 'a' to the console!.

	mov	eax,0b8000h
	mov	edi,eax
	mov	eax,'a'
	stosb
	mov	eax,7
	stosw
thend:	jmp	thend
