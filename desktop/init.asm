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

	mov	di,2808h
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

	
		
	;; "On the 2nd day, He created the GDT. And It was Bad. So He tryed to fix It.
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
	mov	ax,10h		; Selector 2:	Supervisor Data
	mov	ds,ax
	mov	es,ax
	mov	fs,ax
	mov	gs,ax
	mov	ss,ax
	mov	esp,8000h	; We're going to overwrite ourselves with stack!
	mov	ebp,8000h
	
