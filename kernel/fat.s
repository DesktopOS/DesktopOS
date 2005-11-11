	.file	"fat.cpp"
.globl info
	.bss
	.align 4
	.type	info, @object
	.size	info, 4
info:
	.zero	4
.globl drv
	.align 4
	.type	drv, @object
	.size	drv, 4
drv:
	.zero	4
	.section	.rodata
.LC0:
	.string	"/Floppy Disk"
.LC1:
	.string	"/System/Devices/Floppy"
	.text
	.align 2
.globl AddDevice
	.type	AddDevice, @function
AddDevice:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$52, %esp
	movl	$316, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	drv, %eax
	movl	%eax, 8(%esp)
	movl	$.LC0, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel6DeviceC1EPcPNS_6DriverE
	movl	%ebx, -32(%ebp)
	movl	$528, (%esp)
	call	_Znwj
	movl	%eax, %edx
	movl	-32(%ebp), %eax
	movl	%edx, 28(%eax)
	movl	-32(%ebp), %eax
	movl	28(%eax), %eax
	movl	%eax, info
	movl	info, %ebx
	movl	$1, 4(%esp)
	movl	$.LC1, (%esp)
	call	Open
	movl	%eax, (%ebx)
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %ecx
	movl	info, %eax
	leal	12(%eax), %edx
	movl	info, %eax
	movl	(%eax), %eax
	movl	$-1, 12(%esp)
	movl	$0, 8(%esp)
	movl	%edx, 4(%esp)
	movl	%eax, (%esp)
	call	*%ecx
	movl	info, %eax
	addl	$12, %eax
	addl	$17, %eax
	movl	%eax, -28(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$11, %eax
	movl	%eax, -24(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$14, %eax
	movl	%eax, -20(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$16, %eax
	movl	%eax, -16(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$22, %eax
	movl	%eax, -12(%ebp)
	movl	-28(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %eax
	movl	%eax, %edx
	sall	$5, %edx
	movl	-24(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %eax
	leal	(%edx,%eax), %eax
	leal	-1(%eax), %edx
	movl	-24(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %eax
	movl	%eax, -40(%ebp)
	movl	%edx, %eax
	cltd
	idivl	-40(%ebp)
	movl	%eax, -40(%ebp)
	movl	-40(%ebp), %eax
	movl	%eax, -8(%ebp)
	movl	info, %ebx
	movl	-20(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %ecx
	movl	-16(%ebp), %eax
	movzbl	(%eax), %eax
	movzbl	%al, %edx
	movl	-12(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %eax
	imull	%edx, %eax
	leal	(%ecx,%eax), %eax
	addl	-8(%ebp), %eax
	movl	%eax, 8(%ebx)
	movl	info, %ebx
	movl	-20(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %ecx
	movl	-16(%ebp), %eax
	movzbl	(%eax), %eax
	movzbl	%al, %edx
	movl	-12(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %eax
	imull	%edx, %eax
	leal	(%ecx,%eax), %eax
	movl	%eax, 4(%ebx)
	addl	$52, %esp
	popl	%ebx
	leave
	ret
	.size	AddDevice, .-AddDevice
	.align 2
.globl InitializeDriver
	.type	InitializeDriver, @function
InitializeDriver:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	movl	%eax, drv
	call	AddDevice
	leave
	ret
	.size	InitializeDriver, .-InitializeDriver
	.align 2
.globl ClusterToSector
	.type	ClusterToSector, @function
ClusterToSector:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$20, %esp
	movl	8(%ebp), %eax
	movw	%ax, -20(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$13, %eax
	movl	%eax, -4(%ebp)
	movzwl	-20(%ebp), %eax
	leal	-2(%eax), %edx
	movl	-4(%ebp), %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	imull	%eax, %edx
	movl	info, %eax
	movl	8(%eax), %eax
	leal	(%edx,%eax), %eax
	leave
	ret
	.size	ClusterToSector, .-ClusterToSector
	.align 2
.globl GetNextCluster
	.type	GetNextCluster, @function
GetNextCluster:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$52, %esp
	movl	$1024, (%esp)
	call	_Znaj
	movl	%eax, -32(%ebp)
	movl	8(%ebp), %edx
	movl	%edx, %eax
	shrl	$31, %eax
	addl	%edx, %eax
	sarl	%eax
	addl	8(%ebp), %eax
	movl	%eax, -28(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$14, %eax
	movl	%eax, -24(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$11, %eax
	movl	%eax, -20(%ebp)
	movl	-24(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %ecx
	movl	-20(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %edx
	movl	-28(%ebp), %eax
	movl	%edx, %ebx
	cltd
	idivl	%ebx
	leal	(%ecx,%eax), %eax
	movl	%eax, -16(%ebp)
	movl	-20(%ebp), %eax
	movzwl	(%eax), %eax
	movzwl	%ax, %edx
	movl	-28(%ebp), %eax
	movl	%edx, %ecx
	cltd
	idivl	%ecx
	movl	%edx, -12(%ebp)
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %edx
	movl	info, %eax
	movl	(%eax), %ecx
	movl	$-1, 12(%esp)
	movl	-16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	-32(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ecx, (%esp)
	call	*%edx
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %ebx
	movl	-16(%ebp), %edx
	incl	%edx
	movl	-32(%ebp), %ecx
	addl	$512, %ecx
	movl	info, %eax
	movl	(%eax), %eax
	movl	$-1, 12(%esp)
	movl	%edx, 8(%esp)
	movl	%ecx, 4(%esp)
	movl	%eax, (%esp)
	call	*%ebx
	movl	-12(%ebp), %eax
	addl	-32(%ebp), %eax
	movzbl	(%eax), %eax
	movzbw	%al, %ax
	movw	%ax, -6(%ebp)
	movl	-12(%ebp), %eax
	addl	-32(%ebp), %eax
	incl	%eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	sall	$8, %eax
	movl	%eax, %edx
	movzwl	-6(%ebp), %eax
	leal	(%edx,%eax), %eax
	movw	%ax, -6(%ebp)
	movl	8(%ebp), %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L8
	leal	-6(%ebp), %eax
	shrw	$4, (%eax)
	jmp	.L10
.L8:
	leal	-6(%ebp), %eax
	andw	$4095, (%eax)
.L10:
	movl	-32(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movzwl	-6(%ebp), %eax
	addl	$52, %esp
	popl	%ebx
	leave
	ret
	.size	GetNextCluster, .-GetNextCluster
	.align 2
.globl SectorToCluster
	.type	SectorToCluster, @function
SectorToCluster:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movw	%ax, -20(%ebp)
	movl	info, %eax
	addl	$12, %eax
	addl	$13, %eax
	movl	%eax, -4(%ebp)
	movzwl	-20(%ebp), %edx
	movl	info, %eax
	movl	8(%eax), %eax
	subl	%eax, %edx
	movl	-4(%ebp), %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -24(%ebp)
	movl	%edx, %eax
	cltd
	idivl	-24(%ebp)
	movl	%eax, -24(%ebp)
	movl	-24(%ebp), %eax
	addl	$2, %eax
	leave
	ret
	.size	SectorToCluster, .-SectorToCluster
	.align 2
.globl FilenameToDOS
	.type	FilenameToDOS, @function
FilenameToDOS:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	$0, -16(%ebp)
	movb	$0, -9(%ebp)
	movl	$0, -8(%ebp)
	movl	$0, -4(%ebp)
	jmp	.L15
.L16:
	movl	-4(%ebp), %eax
	addl	12(%ebp), %eax
	movzbl	(%eax), %eax
	cmpb	$46, %al
	jne	.L17
	cmpl	$7, -4(%ebp)
	jg	.L19
	jmp	.L21
.L22:
	movl	-16(%ebp), %eax
	addl	8(%ebp), %eax
	movb	$32, (%eax)
	leal	-16(%ebp), %eax
	incl	(%eax)
.L21:
	cmpl	$7, -16(%ebp)
	jle	.L22
.L19:
	movb	$1, -9(%ebp)
	movl	$0, -8(%ebp)
	jmp	.L23
.L17:
	movl	-4(%ebp), %eax
	addl	12(%ebp), %eax
	movzbl	(%eax), %eax
	testb	%al, %al
	jne	.L24
	cmpb	$0, -9(%ebp)
	je	.L26
	cmpl	$2, -8(%ebp)
	jg	.L26
	movl	-8(%ebp), %eax
	movl	%eax, -4(%ebp)
	jmp	.L29
.L30:
	movl	-16(%ebp), %eax
	addl	8(%ebp), %eax
	movb	$32, (%eax)
	leal	-16(%ebp), %eax
	incl	(%eax)
	leal	-4(%ebp), %eax
	incl	(%eax)
.L29:
	cmpl	$2, -4(%ebp)
	jle	.L30
	jmp	.L32
.L26:
	movzbl	-9(%ebp), %eax
	xorl	$1, %eax
	testb	%al, %al
	je	.L23
	movl	-8(%ebp), %eax
	movl	%eax, -4(%ebp)
	jmp	.L35
.L36:
	movl	-16(%ebp), %eax
	addl	8(%ebp), %eax
	movb	$32, (%eax)
	leal	-16(%ebp), %eax
	incl	(%eax)
	leal	-4(%ebp), %eax
	incl	(%eax)
.L35:
	cmpl	$10, -4(%ebp)
	jle	.L36
	jmp	.L32
.L24:
	movl	-16(%ebp), %eax
	movl	%eax, %edx
	addl	8(%ebp), %edx
	movl	-4(%ebp), %eax
	addl	12(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, (%edx)
	leal	-16(%ebp), %eax
	incl	(%eax)
	leal	-8(%ebp), %eax
	incl	(%eax)
.L23:
	leal	-4(%ebp), %eax
	incl	(%eax)
.L15:
	cmpl	$10, -4(%ebp)
	jle	.L16
.L32:
	movl	8(%ebp), %eax
	addl	$11, %eax
	movb	$0, (%eax)
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	ToUppercase
	leave
	ret
	.size	FilenameToDOS, .-FilenameToDOS
	.section	.rodata
.LC2:
	.string	"$CLUSTER"
.LC3:
	.string	"!!!!"
	.text
	.align 2
.globl Query
	.type	Query, @function
Query:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$244, %esp
	cmpl	$3, 16(%ebp)
	jne	.L40
	movl	$4, (%esp)
	call	_Znwj
	movl	%eax, -196(%ebp)
	movl	12(%ebp), %edx
	movl	-196(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	$.LC2, 4(%esp)
	movl	%edx, (%esp)
	call	_ZN6Kernel6Object12GetAttributeEPcPv
	movl	-196(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, -192(%ebp)
	movl	-196(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-192(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, -188(%ebp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object7GetSizeEv
	movl	%eax, (%esp)
	call	_Znaj
	movl	%eax, -184(%ebp)
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %edx
	movl	info, %eax
	movl	(%eax), %ecx
	movl	$-1, 12(%esp)
	movl	-188(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	-184(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ecx, (%esp)
	call	*%edx
	movl	$512, -180(%ebp)
	jmp	.L42
.L43:
	movl	-192(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, -188(%ebp)
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %ebx
	movl	-180(%ebp), %eax
	movl	%eax, %ecx
	addl	-184(%ebp), %ecx
	movl	info, %eax
	movl	(%eax), %edx
	movl	$-1, 12(%esp)
	movl	-188(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	%ecx, 4(%esp)
	movl	%edx, (%esp)
	call	*%ebx
	leal	-180(%ebp), %eax
	addl	$512, (%eax)
.L42:
	movl	-192(%ebp), %eax
	movl	%eax, (%esp)
	call	GetNextCluster
	movl	%eax, -192(%ebp)
	cmpl	$4095, -192(%ebp)
	setne	%al
	testb	%al, %al
	jne	.L43
	movl	$0, -176(%ebp)
	cmpl	$-1, 28(%ebp)
	jne	.L45
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object7GetSizeEv
	movl	%eax, 28(%ebp)
.L45:
	movl	24(%ebp), %eax
	movl	%eax, -172(%ebp)
	jmp	.L47
.L48:
	movl	-176(%ebp), %eax
	movl	%eax, %edx
	addl	20(%ebp), %edx
	movl	-172(%ebp), %eax
	addl	-184(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, (%edx)
	leal	-176(%ebp), %eax
	incl	(%eax)
	leal	-172(%ebp), %eax
	incl	(%eax)
.L47:
	movl	28(%ebp), %eax
	addl	24(%ebp), %eax
	cmpl	-172(%ebp), %eax
	jg	.L48
	movl	-184(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	$0, -216(%ebp)
	jmp	.L50
.L40:
	cmpl	$1, 16(%ebp)
	jne	.L51
	movl	$0, -164(%ebp)
	movl	$256, (%esp)
	call	_Znaj
	movl	%eax, -160(%ebp)
	movl	$0, -156(%ebp)
	movl	info, %eax
	movl	4(%eax), %eax
	movl	%eax, -152(%ebp)
	movl	$512, (%esp)
	call	_Znaj
	movl	%eax, -148(%ebp)
	movl	$256, (%esp)
	call	_Znaj
	movl	%eax, -144(%ebp)
	movl	12(%ebp), %eax
	movl	%eax, -136(%ebp)
	jmp	.L111
.L54:
	cmpb	$47, -165(%ebp)
	jne	.L55
	movl	-156(%ebp), %eax
	addl	-160(%ebp), %eax
	movb	$0, (%eax)
	movl	-160(%ebp), %eax
	movl	%eax, 4(%esp)
	leal	-208(%ebp), %eax
	movl	%eax, (%esp)
	call	FilenameToDOS
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %edx
	movl	info, %eax
	movl	(%eax), %ecx
	movl	$-1, 12(%esp)
	movl	-152(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	-148(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ecx, (%esp)
	call	*%edx
	movl	$0, -132(%ebp)
	jmp	.L57
.L58:
	movl	-132(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	testb	%al, %al
	je	.L59
	movl	-132(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	cmpb	$-27, %al
	je	.L59
	movl	$0, -128(%ebp)
	jmp	.L62
.L63:
	movl	-128(%ebp), %eax
	movl	%eax, %edx
	addl	-144(%ebp), %edx
	movl	-128(%ebp), %eax
	addl	-132(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, (%edx)
	leal	-128(%ebp), %eax
	incl	(%eax)
.L62:
	cmpl	$10, -128(%ebp)
	jle	.L63
	movl	-144(%ebp), %eax
	addl	$11, %eax
	movb	$0, (%eax)
	leal	-208(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	CompareString
	testb	%al, %al
	je	.L59
	movl	-132(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$27, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -124(%ebp)
	movl	-132(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$26, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -120(%ebp)
	leal	-124(%ebp), %eax
	sall	$8, (%eax)
	movl	-120(%ebp), %eax
	addl	-124(%ebp), %eax
	movl	%eax, -140(%ebp)
	movl	-140(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, -152(%ebp)
	movl	-160(%ebp), %eax
	movb	$0, (%eax)
	movl	$0, -156(%ebp)
	jmp	.L66
.L59:
	leal	-132(%ebp), %eax
	addl	$32, (%eax)
.L57:
	cmpl	$511, -132(%ebp)
	jle	.L58
.L66:
	cmpl	$0, -156(%ebp)
	je	.L67
	movl	-152(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	SectorToCluster
	movl	%eax, -152(%ebp)
	jmp	.L69
.L70:
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %ebx
	movl	-152(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, %edx
	movl	info, %eax
	movl	(%eax), %ecx
	movl	$-1, 12(%esp)
	movl	%edx, 8(%esp)
	movl	-148(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ecx, (%esp)
	call	*%ebx
	movl	$0, -116(%ebp)
	jmp	.L71
.L72:
	movl	-116(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	testb	%al, %al
	je	.L73
	movl	-116(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	cmpb	$-27, %al
	je	.L73
	movl	$0, -112(%ebp)
	jmp	.L76
.L77:
	movl	-112(%ebp), %eax
	movl	%eax, %edx
	addl	-144(%ebp), %edx
	movl	-112(%ebp), %eax
	addl	-116(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, (%edx)
	leal	-112(%ebp), %eax
	incl	(%eax)
.L76:
	cmpl	$10, -112(%ebp)
	jle	.L77
	movl	-144(%ebp), %eax
	addl	$11, %eax
	movb	$0, (%eax)
	leal	-208(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	CompareString
	testb	%al, %al
	je	.L73
	movl	-116(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$27, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -108(%ebp)
	movl	-116(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$26, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -104(%ebp)
	leal	-108(%ebp), %eax
	sall	$8, (%eax)
	movl	-104(%ebp), %eax
	addl	-108(%ebp), %eax
	movl	%eax, -140(%ebp)
	movl	-140(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, -152(%ebp)
	movl	-160(%ebp), %eax
	movb	$0, (%eax)
	movl	$0, -156(%ebp)
	jmp	.L67
.L73:
	leal	-116(%ebp), %eax
	addl	$32, (%eax)
.L71:
	cmpl	$511, -116(%ebp)
	jle	.L72
.L69:
	movl	-152(%ebp), %eax
	movl	%eax, (%esp)
	call	GetNextCluster
	movl	%eax, -152(%ebp)
	cmpl	$4095, -152(%ebp)
	setne	%al
	testb	%al, %al
	jne	.L70
	movl	-152(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, -152(%ebp)
.L67:
	cmpl	$0, -156(%ebp)
	je	.L53
	movl	-160(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-148(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	$0, -216(%ebp)
	jmp	.L50
.L55:
	movl	-156(%ebp), %eax
	movl	%eax, %edx
	addl	-160(%ebp), %edx
	movzbl	-165(%ebp), %eax
	movb	%al, (%edx)
	leal	-156(%ebp), %eax
	incl	(%eax)
.L53:
.L111:
	movl	-164(%ebp), %eax
	addl	-136(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, -165(%ebp)
	cmpb	$0, -165(%ebp)
	setne	%dl
	leal	-164(%ebp), %eax
	incl	(%eax)
	testb	%dl, %dl
	jne	.L54
	movl	-156(%ebp), %eax
	addl	-160(%ebp), %eax
	movb	$0, (%eax)
	movl	-160(%ebp), %eax
	movl	%eax, 4(%esp)
	leal	-208(%ebp), %eax
	movl	%eax, (%esp)
	call	FilenameToDOS
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %edx
	movl	info, %eax
	movl	(%eax), %ecx
	movl	$-1, 12(%esp)
	movl	-152(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	-148(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ecx, (%esp)
	call	*%edx
	movl	$0, -100(%ebp)
	jmp	.L84
.L85:
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	testb	%al, %al
	je	.L86
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	cmpb	$-27, %al
	je	.L86
	movl	$0, -96(%ebp)
	jmp	.L89
.L90:
	movl	-96(%ebp), %eax
	movl	%eax, %edx
	addl	-144(%ebp), %edx
	movl	-96(%ebp), %eax
	addl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, (%edx)
	leal	-96(%ebp), %eax
	incl	(%eax)
.L89:
	cmpl	$10, -96(%ebp)
	jle	.L90
	movl	-144(%ebp), %eax
	addl	$11, %eax
	movb	$0, (%eax)
	leal	-208(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	CompareString
	testb	%al, %al
	je	.L86
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$11, %eax
	movzbl	(%eax), %eax
	cmpb	$16, %al
	jne	.L93
	movl	-160(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-148(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	$0, -216(%ebp)
	jmp	.L50
.L93:
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$31, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -92(%ebp)
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$30, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -88(%ebp)
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$29, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -84(%ebp)
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$28, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -80(%ebp)
	leal	-92(%ebp), %eax
	sall	$24, (%eax)
	leal	-88(%ebp), %eax
	sall	$16, (%eax)
	movl	-88(%ebp), %eax
	movl	-92(%ebp), %edx
	addl	%eax, %edx
	leal	-84(%ebp), %eax
	sall	$8, (%eax)
	movl	%edx, %eax
	addl	-84(%ebp), %eax
	addl	-80(%ebp), %eax
	movl	%eax, -76(%ebp)
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$27, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -72(%ebp)
	movl	-100(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$26, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -68(%ebp)
	leal	-72(%ebp), %eax
	sall	$8, (%eax)
	movl	-68(%ebp), %eax
	addl	-72(%ebp), %eax
	movl	%eax, -64(%ebp)
	movl	$312, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	%ebx, (%esp)
	call	_ZN6Kernel6ObjectC1Ev
	movl	%ebx, -60(%ebp)
	movl	-160(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-148(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-60(%ebp), %eax
	movl	%eax, -216(%ebp)
	jmp	.L50
.L86:
	leal	-100(%ebp), %eax
	addl	$32, (%eax)
.L84:
	cmpl	$511, -100(%ebp)
	jle	.L85
	jmp	.L96
.L97:
	movl	info, %eax
	movl	(%eax), %eax
	movl	(%eax), %eax
	addl	$8, %eax
	movl	(%eax), %ebx
	movl	-140(%ebp), %eax
	movzwl	%ax, %eax
	movl	%eax, (%esp)
	call	ClusterToSector
	movl	%eax, %edx
	movl	info, %eax
	movl	(%eax), %ecx
	movl	$-1, 12(%esp)
	movl	%edx, 8(%esp)
	movl	-148(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ecx, (%esp)
	call	*%ebx
	movl	$0, -52(%ebp)
	jmp	.L98
.L99:
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	testb	%al, %al
	je	.L100
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	cmpb	$-27, %al
	je	.L100
	movl	$0, -48(%ebp)
	jmp	.L103
.L104:
	movl	-48(%ebp), %eax
	movl	%eax, %edx
	addl	-144(%ebp), %edx
	movl	-48(%ebp), %eax
	addl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	movzbl	(%eax), %eax
	movb	%al, (%edx)
	leal	-48(%ebp), %eax
	incl	(%eax)
.L103:
	cmpl	$10, -48(%ebp)
	jle	.L104
	movl	-144(%ebp), %eax
	addl	$11, %eax
	movb	$0, (%eax)
	leal	-208(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	CompareString
	testb	%al, %al
	je	.L100
	movl	$0, 4(%esp)
	movl	$.LC3, (%esp)
	call	Panic
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$11, %eax
	movzbl	(%eax), %eax
	cmpb	$16, %al
	jne	.L107
	movl	$312, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	%ebx, (%esp)
	call	_ZN6Kernel6ObjectC1Ev
	movl	%ebx, -8(%ebp)
	movl	-144(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object7SetNameEPc
	movl	-8(%ebp), %edx
	movl	8(%ebp), %eax
	movl	%eax, 292(%edx)
	movl	-160(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-148(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-8(%ebp), %eax
	movl	%eax, -216(%ebp)
	jmp	.L50
.L107:
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$31, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -44(%ebp)
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$30, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -40(%ebp)
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$29, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -36(%ebp)
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$28, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -32(%ebp)
	leal	-44(%ebp), %eax
	sall	$24, (%eax)
	leal	-40(%ebp), %eax
	sall	$16, (%eax)
	movl	-40(%ebp), %eax
	movl	-44(%ebp), %edx
	addl	%eax, %edx
	leal	-36(%ebp), %eax
	sall	$8, (%eax)
	movl	%edx, %eax
	addl	-36(%ebp), %eax
	addl	-32(%ebp), %eax
	movl	%eax, -28(%ebp)
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$27, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -24(%ebp)
	movl	-52(%ebp), %eax
	addl	-148(%ebp), %eax
	addl	$26, %eax
	movzbl	(%eax), %eax
	movzbl	%al, %eax
	movl	%eax, -20(%ebp)
	leal	-24(%ebp), %eax
	sall	$8, (%eax)
	movl	-20(%ebp), %eax
	addl	-24(%ebp), %eax
	movl	%eax, -16(%ebp)
	movl	$312, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	%ebx, (%esp)
	call	_ZN6Kernel6ObjectC1Ev
	movl	%ebx, -12(%ebp)
	movl	-144(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-12(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object7SetNameEPc
	movl	-28(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	%edx, 300(%eax)
	movl	-16(%ebp), %eax
	movl	$0, 16(%esp)
	movl	$1, 12(%esp)
	movl	%eax, 8(%esp)
	movl	$.LC2, 4(%esp)
	movl	-12(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object12SetAttributeEPcPvNS_13AttributeTypeEj
	movl	-12(%ebp), %edx
	movl	8(%ebp), %eax
	movl	%eax, 292(%edx)
	movl	-160(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-148(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-144(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
	movl	-12(%ebp), %eax
	movl	%eax, -216(%ebp)
	jmp	.L50
.L100:
	leal	-52(%ebp), %eax
	addl	$32, (%eax)
.L98:
	cmpl	$511, -52(%ebp)
	jle	.L99
.L96:
	movl	-140(%ebp), %eax
	movl	%eax, (%esp)
	call	GetNextCluster
	movl	%eax, -140(%ebp)
	cmpl	$4095, -140(%ebp)
	setne	%al
	testb	%al, %al
	jne	.L97
	movl	$0, -216(%ebp)
	jmp	.L50
.L51:
	movl	$0, -216(%ebp)
.L50:
	movl	-216(%ebp), %eax
	addl	$244, %esp
	popl	%ebx
	leave
	ret
	.size	Query, .-Query
	.ident	"GCC: (GNU) 4.0.2 20050808 (prerelease) (Ubuntu 4.0.1-4ubuntu9)"
	.section	.note.GNU-stack,"",@progbits
