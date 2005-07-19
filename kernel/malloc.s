	.file	"malloc.cpp"
	.text
	.align 2
	.type	_Z14largebin_indexj, @function
_Z14largebin_indexj:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$12, %esp
	movl	8(%ebp), %eax
	shrl	$8, %eax
	movl	%eax, -4(%ebp)
	cmpl	$65535, -4(%ebp)
	jbe	.L2
	movl	$95, -12(%ebp)
	jmp	.L1
.L2:
#APP
	bsrl -4(%ebp),%eax
	
#NO_APP
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %eax
	leal	0(,%eax,4), %edx
	movl	-8(%ebp), %ecx
	addl	$6, %ecx
	movl	8(%ebp), %eax
	shrl	%cl, %eax
	andl	$3, %eax
	addl	%eax, %edx
	addl	$32, %edx
	movl	%edx, -12(%ebp)
.L1:
	movl	-12(%ebp), %eax
	leave
	ret
	.size	_Z14largebin_indexj, .-_Z14largebin_indexj
	.local	av_
	.comm	av_,888,32
	.align 2
	.type	_Z17malloc_init_stateP12malloc_state, @function
_Z17malloc_init_stateP12malloc_state:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	$1, -4(%ebp)
.L4:
	cmpl	$95, -4(%ebp)
	jle	.L7
	jmp	.L5
.L7:
	movl	-4(%ebp), %eax
	sall	$3, %eax
	addl	8(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %ecx
	movl	-8(%ebp), %edx
	movl	-8(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	%eax, 8(%ecx)
	leal	-4(%ebp), %eax
	incl	(%eax)
	jmp	.L4
.L5:
	movl	8(%ebp), %eax
	movl	$0, 840(%eax)
	movl	8(%ebp), %eax
	movl	$0, 852(%eax)
	movl	8(%ebp), %eax
	movl	$262144, 844(%eax)
	movl	8(%ebp), %eax
	movl	$262144, 836(%eax)
	movl	8(%ebp), %edx
	movl	8(%ebp), %eax
	movl	864(%eax), %eax
	andl	$-2, %eax
	movl	%eax, 864(%edx)
	movl	8(%ebp), %edx
	movl	8(%ebp), %eax
	movl	(%eax), %eax
	andl	$3, %eax
	orl	$72, %eax
	movl	%eax, (%edx)
	movl	8(%ebp), %edx
	movl	8(%ebp), %eax
	addl	$52, %eax
	movl	%eax, 44(%edx)
	movl	8(%ebp), %eax
	movl	$4096, 860(%eax)
	leave
	ret
	.size	_Z17malloc_init_stateP12malloc_state, .-_Z17malloc_init_stateP12malloc_state
	.align 2
	.type	_Z9sYSMALLOcjP12malloc_state, @function
_Z9sYSMALLOcjP12malloc_state:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$84, %esp
	movl	12(%ebp), %eax
	movl	860(%eax), %eax
	decl	%eax
	movl	%eax, -64(%ebp)
	movl	12(%ebp), %eax
	movl	(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	je	.L9
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
	movl	8(%ebp), %eax
	subl	$7, %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -72(%ebp)
	jmp	.L8
.L9:
	movl	12(%ebp), %eax
	movl	44(%eax), %eax
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -12(%ebp)
	movl	-12(%ebp), %eax
	addl	-8(%ebp), %eax
	movl	%eax, -16(%ebp)
	movl	$-1, -32(%ebp)
	movl	$-1, -24(%ebp)
	movl	12(%ebp), %eax
	movl	840(%eax), %eax
	addl	8(%ebp), %eax
	addl	$16, %eax
	movl	%eax, -20(%ebp)
	movl	12(%ebp), %eax
	movl	864(%eax), %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L10
	movl	-12(%ebp), %edx
	leal	-20(%ebp), %eax
	subl	%edx, (%eax)
.L10:
	movl	-64(%ebp), %eax
	movl	-20(%ebp), %edx
	addl	%eax, %edx
	movl	-64(%ebp), %eax
	notl	%eax
	andl	%edx, %eax
	movl	%eax, -20(%ebp)
	cmpl	$0, -20(%ebp)
	jle	.L11
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	-20(%ebp), %eax
	movl	%eax, (%esp)
	call	AllocateVirtualMemory
	movl	%eax, -24(%ebp)
.L11:
	cmpl	$-1, -24(%ebp)
	je	.L12
	movl	12(%ebp), %ecx
	movl	12(%ebp), %edx
	movl	-20(%ebp), %eax
	addl	872(%edx), %eax
	movl	%eax, 872(%ecx)
	movl	-24(%ebp), %eax
	cmpl	-16(%ebp), %eax
	jne	.L13
	cmpl	$-1, -32(%ebp)
	jne	.L13
	movl	-8(%ebp), %edx
	movl	-12(%ebp), %eax
	addl	-20(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	jmp	.L14
.L13:
	movl	$0, -36(%ebp)
	movl	$0, -40(%ebp)
	movl	$0, -28(%ebp)
	movl	-24(%ebp), %eax
	movl	%eax, -44(%ebp)
	movl	12(%ebp), %eax
	movl	864(%eax), %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L15
	cmpl	$0, -12(%ebp)
	je	.L15
	movl	-24(%ebp), %eax
	cmpl	-16(%ebp), %eax
	jae	.L15
	movl	12(%ebp), %eax
	movl	12(%ebp), %edx
	movl	864(%edx), %edx
	andl	$-2, %edx
	movl	%edx, 864(%eax)
.L15:
	movl	12(%ebp), %eax
	movl	864(%eax), %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L16
	cmpl	$0, -12(%ebp)
	je	.L17
	movl	12(%ebp), %ebx
	movl	12(%ebp), %ecx
	movl	-16(%ebp), %edx
	movl	-24(%ebp), %eax
	subl	%edx, %eax
	addl	872(%ecx), %eax
	movl	%eax, 872(%ebx)
.L17:
	movl	-24(%ebp), %eax
	addl	$8, %eax
	andl	$7, %eax
	movl	%eax, -36(%ebp)
	cmpl	$0, -36(%ebp)
	je	.L18
	movl	$8, %eax
	subl	-36(%ebp), %eax
	movl	%eax, -28(%ebp)
	movl	-28(%ebp), %edx
	leal	-44(%ebp), %eax
	addl	%edx, (%eax)
.L18:
	movl	-12(%ebp), %edx
	leal	-28(%ebp), %eax
	addl	%edx, (%eax)
	movl	-20(%ebp), %eax
	addl	-24(%ebp), %eax
	addl	-28(%ebp), %eax
	movl	%eax, -40(%ebp)
	movl	-64(%ebp), %eax
	movl	-40(%ebp), %edx
	addl	%eax, %edx
	movl	-64(%ebp), %eax
	notl	%eax
	andl	%edx, %eax
	movl	%eax, %edx
	subl	-40(%ebp), %edx
	leal	-28(%ebp), %eax
	addl	%edx, (%eax)
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	-28(%ebp), %eax
	movl	%eax, (%esp)
	call	AllocateVirtualMemory
	movl	%eax, -32(%ebp)
	cmpl	$-1, -32(%ebp)
	jne	.L19
	movl	$0, -28(%ebp)
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	$0, (%esp)
	call	AllocateVirtualMemory
	movl	%eax, -32(%ebp)
	jmp	.L22
.L19:
	movl	-32(%ebp), %eax
	cmpl	-24(%ebp), %eax
	jae	.L22
	movl	-20(%ebp), %eax
	addl	-24(%ebp), %eax
	movl	%eax, -32(%ebp)
	movl	$0, -28(%ebp)
	movl	12(%ebp), %edx
	movl	12(%ebp), %eax
	movl	864(%eax), %eax
	andl	$-2, %eax
	movl	%eax, 864(%edx)
	jmp	.L22
.L16:
	cmpl	$-1, -32(%ebp)
	jne	.L22
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	$0, (%esp)
	call	AllocateVirtualMemory
	movl	%eax, -32(%ebp)
	movl	12(%ebp), %ebx
	movl	12(%ebp), %ecx
	movl	-24(%ebp), %edx
	movl	-32(%ebp), %eax
	subl	%edx, %eax
	subl	-20(%ebp), %eax
	addl	872(%ecx), %eax
	movl	%eax, 872(%ebx)
.L22:
	cmpl	$-1, -32(%ebp)
	je	.L14
	movl	12(%ebp), %edx
	movl	-44(%ebp), %eax
	movl	%eax, 44(%edx)
	movl	12(%ebp), %eax
	movl	44(%eax), %ecx
	movl	-44(%ebp), %edx
	movl	-32(%ebp), %eax
	subl	%edx, %eax
	addl	-28(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%ecx)
	movl	12(%ebp), %ecx
	movl	12(%ebp), %edx
	movl	-28(%ebp), %eax
	addl	872(%edx), %eax
	movl	%eax, 872(%ecx)
	cmpl	$0, -12(%ebp)
	je	.L14
	movl	-12(%ebp), %eax
	subl	$12, %eax
	andl	$-8, %eax
	movl	%eax, -12(%ebp)
	movl	-8(%ebp), %edx
	movl	-12(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-12(%ebp), %eax
	addl	-8(%ebp), %eax
	movl	$5, 4(%eax)
	movl	-12(%ebp), %eax
	addl	-8(%ebp), %eax
	addl	$4, %eax
	movl	$5, 4(%eax)
	cmpl	$15, -12(%ebp)
	jbe	.L14
	movl	12(%ebp), %eax
	movl	836(%eax), %eax
	movl	%eax, -68(%ebp)
	movl	12(%ebp), %eax
	movl	$-1, 836(%eax)
	movl	-8(%ebp), %eax
	addl	$8, %eax
	movl	%eax, (%esp)
	call	free
	movl	12(%ebp), %edx
	movl	-68(%ebp), %eax
	movl	%eax, 836(%edx)
.L14:
	movl	12(%ebp), %eax
	movl	872(%eax), %eax
	movl	%eax, -60(%ebp)
	movl	12(%ebp), %edx
	movl	-60(%ebp), %eax
	cmpl	876(%edx), %eax
	jbe	.L27
	movl	12(%ebp), %edx
	movl	-60(%ebp), %eax
	movl	%eax, 876(%edx)
.L27:
	movl	12(%ebp), %eax
	movl	868(%eax), %edx
	leal	-60(%ebp), %eax
	addl	%edx, (%eax)
	movl	12(%ebp), %edx
	movl	-60(%ebp), %eax
	cmpl	884(%edx), %eax
	jbe	.L28
	movl	12(%ebp), %edx
	movl	-60(%ebp), %eax
	movl	%eax, 884(%edx)
.L28:
	movl	12(%ebp), %eax
	movl	44(%eax), %eax
	movl	%eax, -48(%ebp)
	movl	-48(%ebp), %edx
	movl	$-4, %eax
	andl	4(%edx), %eax
	movl	%eax, -20(%ebp)
	movl	8(%ebp), %eax
	addl	$16, %eax
	cmpl	%eax, -20(%ebp)
	jb	.L12
	movl	8(%ebp), %edx
	movl	-20(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -56(%ebp)
	movl	8(%ebp), %eax
	addl	-48(%ebp), %eax
	movl	%eax, -52(%ebp)
	movl	12(%ebp), %edx
	movl	-52(%ebp), %eax
	movl	%eax, 44(%edx)
	movl	-48(%ebp), %edx
	movl	8(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-52(%ebp), %edx
	movl	-56(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-48(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -72(%ebp)
	jmp	.L8
.L12:
	movl	$0, -72(%ebp)
.L8:
	movl	-72(%ebp), %eax
	addl	$84, %esp
	popl	%ebx
	leave
	ret
	.size	_Z9sYSMALLOcjP12malloc_state, .-_Z9sYSMALLOcjP12malloc_state
	.align 2
	.type	_Z7sYSTRImjP12malloc_state, @function
_Z7sYSTRImjP12malloc_state:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$56, %esp
	movl	12(%ebp), %eax
	movl	860(%eax), %eax
	movl	%eax, -24(%ebp)
	movl	12(%ebp), %eax
	movl	44(%eax), %edx
	movl	$-4, %eax
	andl	4(%edx), %eax
	movl	%eax, -4(%ebp)
	movl	8(%ebp), %edx
	movl	-4(%ebp), %eax
	subl	%edx, %eax
	addl	-24(%ebp), %eax
	leal	-17(%eax), %edx
	leal	-24(%ebp), %eax
	movl	%eax, -32(%ebp)
	movl	%edx, %eax
	movl	-32(%ebp), %ecx
	movl	$0, %edx
	divl	(%ecx)
	movl	%eax, -32(%ebp)
	movl	-32(%ebp), %eax
	decl	%eax
	imull	-24(%ebp), %eax
	movl	%eax, -8(%ebp)
	cmpl	$0, -8(%ebp)
	jle	.L31
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	$0, (%esp)
	call	AllocateVirtualMemory
	movl	%eax, -16(%ebp)
	movl	12(%ebp), %eax
	movl	-4(%ebp), %edx
	movl	44(%eax), %eax
	addl	%edx, %eax
	cmpl	%eax, -16(%ebp)
	jne	.L31
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	-8(%ebp), %eax
	negl	%eax
	movl	%eax, (%esp)
	call	AllocateVirtualMemory
	movl	$2, 8(%esp)
	movl	$0, 4(%esp)
	movl	$0, (%esp)
	call	AllocateVirtualMemory
	movl	%eax, -20(%ebp)
	cmpl	$-1, -20(%ebp)
	je	.L31
	movl	-20(%ebp), %eax
	movl	-16(%ebp), %edx
	subl	%eax, %edx
	movl	%edx, %eax
	movl	%eax, -12(%ebp)
	cmpl	$0, -12(%ebp)
	je	.L31
	movl	12(%ebp), %ecx
	movl	12(%ebp), %eax
	movl	-12(%ebp), %edx
	movl	872(%eax), %eax
	subl	%edx, %eax
	movl	%eax, 872(%ecx)
	movl	12(%ebp), %eax
	movl	44(%eax), %ecx
	movl	-12(%ebp), %edx
	movl	-4(%ebp), %eax
	subl	%edx, %eax
	orl	$1, %eax
	movl	%eax, 4(%ecx)
	movl	$1, -28(%ebp)
	jmp	.L30
.L31:
	movl	$0, -28(%ebp)
.L30:
	movl	-28(%ebp), %eax
	leave
	ret
	.size	_Z7sYSTRImjP12malloc_state, .-_Z7sYSTRImjP12malloc_state
	.align 2
.globl malloc
	.type	malloc, @function
malloc:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%edi
	pushl	%esi
	pushl	%ebx
	subl	$76, %esp
	movl	$av_, -16(%ebp)
	cmpl	$-33, 8(%ebp)
	jbe	.L36
	movl	$0, -76(%ebp)
	jmp	.L35
.L36:
	movl	8(%ebp), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L37
	movl	8(%ebp), %eax
	addl	$11, %eax
	movl	%eax, -80(%ebp)
	andl	$-8, -80(%ebp)
	jmp	.L38
.L37:
	movl	$16, -80(%ebp)
.L38:
	movl	-80(%ebp), %eax
	movl	%eax, -20(%ebp)
	movl	-16(%ebp), %eax
	movzbl	(%eax), %eax
	xorl	$1, %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L39
	movl	-16(%ebp), %eax
	cmpl	$0, (%eax)
	jne	.L41
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
	jmp	.L41
.L39:
	movl	-16(%ebp), %edx
	movl	-20(%ebp), %eax
	cmpl	(%edx), %eax
	ja	.L42
	movl	-20(%ebp), %eax
	shrl	$3, %eax
	sall	$2, %eax
	addl	-16(%ebp), %eax
	subl	$4, %eax
	movl	%eax, -32(%ebp)
	movl	-32(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, -36(%ebp)
	testl	%eax, %eax
	je	.L42
	movl	-32(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, (%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L42:
	cmpl	$255, -20(%ebp)
	ja	.L44
	movl	-20(%ebp), %eax
	shrl	$3, %eax
	movl	%eax, -24(%ebp)
	movl	-24(%ebp), %eax
	sall	$3, %eax
	addl	-16(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -28(%ebp)
	movl	-28(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -36(%ebp)
	cmpl	-28(%ebp), %eax
	je	.L46
	movl	-36(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -72(%ebp)
	movl	-20(%ebp), %eax
	movl	-36(%ebp), %edx
	addl	%eax, %edx
	movl	-20(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-28(%ebp), %edx
	movl	-72(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-72(%ebp), %edx
	movl	-28(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L44:
	movl	-20(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z14largebin_indexj
	movl	%eax, -24(%ebp)
	movl	-16(%ebp), %eax
	movl	(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	je	.L46
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
.L46:
	nop
.L48:
	movl	-16(%ebp), %eax
	addl	$52, %eax
	movl	12(%eax), %edx
	movl	%edx, -36(%ebp)
	movl	-16(%ebp), %eax
	addl	$52, %eax
	cmpl	%eax, %edx
	jne	.L50
	jmp	.L49
.L50:
	movl	-36(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -72(%ebp)
	movl	-36(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -40(%ebp)
	cmpl	$255, -20(%ebp)
	ja	.L51
	movl	-16(%ebp), %eax
	addl	$52, %eax
	cmpl	%eax, -72(%ebp)
	jne	.L51
	movl	-16(%ebp), %edx
	movl	-36(%ebp), %eax
	cmpl	48(%edx), %eax
	jne	.L51
	movl	-20(%ebp), %eax
	addl	$16, %eax
	cmpl	%eax, -40(%ebp)
	jbe	.L51
	movl	-20(%ebp), %edx
	movl	-40(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -52(%ebp)
	movl	-20(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	%eax, -48(%ebp)
	movl	-16(%ebp), %ecx
	addl	$52, %ecx
	movl	-16(%ebp), %edx
	addl	$52, %edx
	movl	-48(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	%eax, 12(%ecx)
	movl	-16(%ebp), %edx
	movl	-48(%ebp), %eax
	movl	%eax, 48(%edx)
	movl	-48(%ebp), %ecx
	movl	-48(%ebp), %edx
	movl	-16(%ebp), %eax
	addl	$52, %eax
	movl	%eax, 8(%edx)
	movl	8(%edx), %eax
	movl	%eax, 12(%ecx)
	movl	-36(%ebp), %edx
	movl	-20(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-48(%ebp), %edx
	movl	-52(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-52(%ebp), %eax
	movl	-48(%ebp), %edx
	addl	%eax, %edx
	movl	-52(%ebp), %eax
	movl	%eax, (%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L51:
	movl	-16(%ebp), %edx
	addl	$52, %edx
	movl	-72(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-72(%ebp), %edx
	movl	-16(%ebp), %eax
	addl	$52, %eax
	movl	%eax, 8(%edx)
	movl	-40(%ebp), %eax
	cmpl	-20(%ebp), %eax
	jne	.L52
	movl	-40(%ebp), %eax
	movl	-36(%ebp), %edx
	addl	%eax, %edx
	movl	-40(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L52:
	cmpl	$255, -40(%ebp)
	ja	.L53
	movl	-40(%ebp), %eax
	shrl	$3, %eax
	movl	%eax, -44(%ebp)
	movl	-44(%ebp), %eax
	sall	$3, %eax
	addl	-16(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -72(%ebp)
	movl	-72(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -68(%ebp)
	jmp	.L54
.L53:
	movl	-40(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z14largebin_indexj
	movl	%eax, -44(%ebp)
	movl	-44(%ebp), %eax
	sall	$3, %eax
	addl	-16(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -72(%ebp)
	movl	-72(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -68(%ebp)
	movl	-68(%ebp), %eax
	cmpl	-72(%ebp), %eax
	je	.L54
	movl	-72(%ebp), %eax
	movl	12(%eax), %edx
	movl	-40(%ebp), %eax
	cmpl	4(%edx), %eax
	jae	.L56
	movl	-72(%ebp), %eax
	movl	%eax, -68(%ebp)
	movl	-72(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -72(%ebp)
	jmp	.L54
.L56:
	cmpl	$255, -40(%ebp)
	jbe	.L54
	leal	-40(%ebp), %eax
	orl	$1, (%eax)
.L59:
	movl	-68(%ebp), %edx
	movl	-40(%ebp), %eax
	cmpl	4(%edx), %eax
	jb	.L61
	jmp	.L60
.L61:
	movl	-68(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -68(%ebp)
	jmp	.L59
.L60:
	movl	-68(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -72(%ebp)
.L54:
	movl	-16(%ebp), %esi
	movl	-44(%ebp), %eax
	movl	%eax, %edi
	sarl	$5, %edi
	movl	-16(%ebp), %ebx
	movl	-44(%ebp), %eax
	movl	%eax, %edx
	sarl	$5, %edx
	movl	-44(%ebp), %ecx
	andl	$31, %ecx
	movl	$1, %eax
	sall	%cl, %eax
	orl	820(%ebx,%edx,4), %eax
	movl	%eax, 820(%esi,%edi,4)
	movl	-36(%ebp), %edx
	movl	-72(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-36(%ebp), %edx
	movl	-68(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-68(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-72(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	%eax, 8(%edx)
	jmp	.L48
.L49:
	cmpl	$255, -20(%ebp)
	jbe	.L62
	movl	-24(%ebp), %eax
	sall	$3, %eax
	addl	-16(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -28(%ebp)
	movl	-28(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -36(%ebp)
.L63:
	movl	-36(%ebp), %eax
	cmpl	-28(%ebp), %eax
	jne	.L66
	jmp	.L62
.L66:
	movl	-36(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -40(%ebp)
	movl	-40(%ebp), %eax
	cmpl	-20(%ebp), %eax
	jb	.L65
	movl	-20(%ebp), %edx
	movl	-40(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -52(%ebp)
	movl	-36(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -68(%ebp)
	movl	-36(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -72(%ebp)
	movl	-68(%ebp), %edx
	movl	-72(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-72(%ebp), %edx
	movl	-68(%ebp), %eax
	movl	%eax, 8(%edx)
	cmpl	$15, -52(%ebp)
	ja	.L68
	movl	-40(%ebp), %eax
	movl	-36(%ebp), %edx
	addl	%eax, %edx
	movl	-40(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L68:
	movl	-20(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	%eax, -48(%ebp)
	movl	-16(%ebp), %ecx
	addl	$52, %ecx
	movl	-16(%ebp), %edx
	addl	$52, %edx
	movl	-48(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	%eax, 12(%ecx)
	movl	-48(%ebp), %ecx
	movl	-48(%ebp), %edx
	movl	-16(%ebp), %eax
	addl	$52, %eax
	movl	%eax, 8(%edx)
	movl	8(%edx), %eax
	movl	%eax, 12(%ecx)
	movl	-36(%ebp), %edx
	movl	-20(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-48(%ebp), %edx
	movl	-52(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-52(%ebp), %eax
	movl	-48(%ebp), %edx
	addl	%eax, %edx
	movl	-52(%ebp), %eax
	movl	%eax, (%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L65:
	movl	-36(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -36(%ebp)
	jmp	.L63
.L62:
	leal	-24(%ebp), %eax
	incl	(%eax)
	movl	-24(%ebp), %eax
	sall	$3, %eax
	addl	-16(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -28(%ebp)
	movl	-24(%ebp), %eax
	shrl	$5, %eax
	movl	%eax, -56(%ebp)
	movl	-16(%ebp), %edx
	movl	-56(%ebp), %eax
	movl	820(%edx,%eax,4), %eax
	movl	%eax, -64(%ebp)
	movl	-24(%ebp), %ecx
	andl	$31, %ecx
	movl	$1, %eax
	sall	%cl, %eax
	movl	%eax, -60(%ebp)
.L70:
	movl	-60(%ebp), %eax
	cmpl	-64(%ebp), %eax
	ja	.L75
	cmpl	$0, -60(%ebp)
	jne	.L73
.L75:
	leal	-56(%ebp), %eax
	incl	(%eax)
	cmpl	$2, -56(%ebp)
	jbe	.L77
	jmp	.L41
.L77:
	movl	-16(%ebp), %eax
	movl	-56(%ebp), %edx
	movl	820(%eax,%edx,4), %eax
	movl	%eax, -64(%ebp)
	testl	%eax, %eax
	je	.L75
	movl	-56(%ebp), %eax
	sall	$8, %eax
	addl	-16(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -28(%ebp)
	movl	$1, -60(%ebp)
.L73:
	nop
.L80:
	movl	-64(%ebp), %eax
	andl	-60(%ebp), %eax
	testl	%eax, %eax
	je	.L82
	jmp	.L81
.L82:
	leal	-28(%ebp), %eax
	addl	$8, (%eax)
	leal	-60(%ebp), %eax
	sall	(%eax)
	jmp	.L80
.L81:
	movl	-28(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -36(%ebp)
	movl	-36(%ebp), %eax
	cmpl	-28(%ebp), %eax
	jne	.L83
	movl	-16(%ebp), %ebx
	movl	-56(%ebp), %ecx
	movl	-60(%ebp), %eax
	movl	%eax, %edx
	notl	%edx
	leal	-64(%ebp), %eax
	andl	%edx, (%eax)
	movl	-64(%ebp), %eax
	movl	%eax, 820(%ebx,%ecx,4)
	leal	-28(%ebp), %eax
	addl	$8, (%eax)
	leal	-60(%ebp), %eax
	sall	(%eax)
	jmp	.L70
.L83:
	movl	-36(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -40(%ebp)
	movl	-20(%ebp), %edx
	movl	-40(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -52(%ebp)
	movl	-36(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -72(%ebp)
	movl	-28(%ebp), %edx
	movl	-72(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-72(%ebp), %edx
	movl	-28(%ebp), %eax
	movl	%eax, 8(%edx)
	cmpl	$15, -52(%ebp)
	ja	.L85
	movl	-40(%ebp), %eax
	movl	-36(%ebp), %edx
	addl	%eax, %edx
	movl	-40(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L85:
	movl	-20(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	%eax, -48(%ebp)
	movl	-16(%ebp), %ecx
	addl	$52, %ecx
	movl	-16(%ebp), %edx
	addl	$52, %edx
	movl	-48(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	%eax, 12(%ecx)
	movl	-48(%ebp), %ecx
	movl	-48(%ebp), %edx
	movl	-16(%ebp), %eax
	addl	$52, %eax
	movl	%eax, 8(%edx)
	movl	8(%edx), %eax
	movl	%eax, 12(%ecx)
	cmpl	$255, -20(%ebp)
	ja	.L87
	movl	-16(%ebp), %edx
	movl	-48(%ebp), %eax
	movl	%eax, 48(%edx)
.L87:
	movl	-36(%ebp), %edx
	movl	-20(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-48(%ebp), %edx
	movl	-52(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-52(%ebp), %eax
	movl	-48(%ebp), %edx
	addl	%eax, %edx
	movl	-52(%ebp), %eax
	movl	%eax, (%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L41:
	movl	-16(%ebp), %eax
	movl	44(%eax), %eax
	movl	%eax, -36(%ebp)
	movl	-36(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -40(%ebp)
	movl	-20(%ebp), %eax
	addl	$16, %eax
	cmpl	%eax, -40(%ebp)
	jb	.L88
	movl	-20(%ebp), %edx
	movl	-40(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -52(%ebp)
	movl	-20(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	%eax, -48(%ebp)
	movl	-16(%ebp), %edx
	movl	-48(%ebp), %eax
	movl	%eax, 44(%edx)
	movl	-36(%ebp), %edx
	movl	-20(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-48(%ebp), %edx
	movl	-52(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -76(%ebp)
	jmp	.L35
.L88:
	movl	-16(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-20(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z9sYSMALLOcjP12malloc_state
	movl	%eax, -76(%ebp)
.L35:
	movl	-76(%ebp), %eax
	addl	$76, %esp
	popl	%ebx
	popl	%esi
	popl	%edi
	leave
	ret
	.size	malloc, .-malloc
	.align 2
.globl free
	.type	free, @function
free:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$56, %esp
	movl	$av_, -4(%ebp)
	cmpl	$0, 8(%ebp)
	je	.L89
	movl	8(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -12(%ebp)
	movl	-4(%ebp), %edx
	movl	-12(%ebp), %eax
	cmpl	(%edx), %eax
	ja	.L91
	movl	-4(%ebp), %edx
	movl	-4(%ebp), %eax
	movl	(%eax), %eax
	orl	$3, %eax
	movl	%eax, (%edx)
	movl	-12(%ebp), %eax
	shrl	$3, %eax
	sall	$2, %eax
	addl	-4(%ebp), %eax
	subl	$4, %eax
	movl	%eax, -16(%ebp)
	movl	-8(%ebp), %edx
	movl	-16(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, 8(%edx)
	movl	-16(%ebp), %edx
	movl	-8(%ebp), %eax
	movl	%eax, (%edx)
	jmp	.L89
.L91:
	movl	-8(%ebp), %eax
	movl	4(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	jne	.L89
	movl	-4(%ebp), %edx
	movl	-4(%ebp), %eax
	movl	(%eax), %eax
	orl	$1, %eax
	movl	%eax, (%edx)
	movl	-12(%ebp), %eax
	addl	-8(%ebp), %eax
	movl	%eax, -20(%ebp)
	movl	-20(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -24(%ebp)
	movl	-8(%ebp), %eax
	movzbl	4(%eax), %eax
	xorl	$1, %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L94
	movl	-8(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, -32(%ebp)
	movl	-32(%ebp), %edx
	leal	-12(%ebp), %eax
	addl	%edx, (%eax)
	movl	-32(%ebp), %edx
	leal	-8(%ebp), %eax
	subl	%edx, (%eax)
	movl	-8(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -40(%ebp)
	movl	-8(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -36(%ebp)
	movl	-40(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-36(%ebp), %edx
	movl	-40(%ebp), %eax
	movl	%eax, 8(%edx)
.L94:
	movl	-4(%ebp), %edx
	movl	-20(%ebp), %eax
	cmpl	44(%edx), %eax
	je	.L95
	movl	-24(%ebp), %eax
	addl	-20(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	movl	%eax, -28(%ebp)
	movl	-20(%ebp), %edx
	movl	-24(%ebp), %eax
	movl	%eax, 4(%edx)
	cmpl	$0, -28(%ebp)
	jne	.L96
	movl	-20(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -40(%ebp)
	movl	-20(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -36(%ebp)
	movl	-40(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-36(%ebp), %edx
	movl	-40(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-24(%ebp), %edx
	leal	-12(%ebp), %eax
	addl	%edx, (%eax)
.L96:
	movl	-4(%ebp), %eax
	addl	$52, %eax
	movl	%eax, -36(%ebp)
	movl	-36(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -40(%ebp)
	movl	-8(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-8(%ebp), %edx
	movl	-40(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-36(%ebp), %edx
	movl	-8(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-40(%ebp), %edx
	movl	-8(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-8(%ebp), %edx
	movl	-12(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-12(%ebp), %eax
	movl	-8(%ebp), %edx
	addl	%eax, %edx
	movl	-12(%ebp), %eax
	movl	%eax, (%edx)
	jmp	.L97
.L95:
	movl	-24(%ebp), %edx
	leal	-12(%ebp), %eax
	addl	%edx, (%eax)
	movl	-8(%ebp), %edx
	movl	-12(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-4(%ebp), %edx
	movl	-8(%ebp), %eax
	movl	%eax, 44(%edx)
.L97:
	cmpl	$131071, -12(%ebp)
	jbe	.L89
	movl	-4(%ebp), %eax
	movl	(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	je	.L89
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
.L89:
	leave
	ret
	.size	free, .-free
	.align 2
	.type	_Z18malloc_consolidateP12malloc_state, @function
_Z18malloc_consolidateP12malloc_state:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$56, %esp
	movl	8(%ebp), %eax
	cmpl	$0, (%eax)
	je	.L102
	movl	8(%ebp), %edx
	movl	8(%ebp), %eax
	movl	(%eax), %eax
	andl	$-3, %eax
	movl	%eax, (%edx)
	movl	8(%ebp), %eax
	addl	$52, %eax
	movl	%eax, -20(%ebp)
	movl	8(%ebp), %eax
	movl	(%eax), %eax
	shrl	$3, %eax
	sall	$2, %eax
	addl	8(%ebp), %eax
	subl	$4, %eax
	movl	%eax, -8(%ebp)
	movl	8(%ebp), %eax
	addl	$4, %eax
	movl	%eax, -4(%ebp)
.L103:
	movl	-4(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, -12(%ebp)
	testl	%eax, %eax
	je	.L105
	movl	-4(%ebp), %eax
	movl	$0, (%eax)
.L107:
	movl	-12(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -16(%ebp)
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-2, %eax
	movl	%eax, -32(%ebp)
	movl	-32(%ebp), %eax
	addl	-12(%ebp), %eax
	movl	%eax, -28(%ebp)
	movl	-28(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -36(%ebp)
	movl	-12(%ebp), %eax
	movzbl	4(%eax), %eax
	xorl	$1, %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L110
	movl	-12(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, -40(%ebp)
	movl	-40(%ebp), %edx
	leal	-32(%ebp), %eax
	addl	%edx, (%eax)
	movl	-40(%ebp), %edx
	leal	-12(%ebp), %eax
	subl	%edx, (%eax)
	movl	-12(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -52(%ebp)
	movl	-12(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -48(%ebp)
	movl	-52(%ebp), %edx
	movl	-48(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-48(%ebp), %edx
	movl	-52(%ebp), %eax
	movl	%eax, 8(%edx)
.L110:
	movl	8(%ebp), %edx
	movl	-28(%ebp), %eax
	cmpl	44(%edx), %eax
	je	.L111
	movl	-36(%ebp), %eax
	addl	-28(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	movl	%eax, -44(%ebp)
	movl	-28(%ebp), %edx
	movl	-36(%ebp), %eax
	movl	%eax, 4(%edx)
	cmpl	$0, -44(%ebp)
	jne	.L112
	movl	-36(%ebp), %edx
	leal	-32(%ebp), %eax
	addl	%edx, (%eax)
	movl	-28(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -52(%ebp)
	movl	-28(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -48(%ebp)
	movl	-52(%ebp), %edx
	movl	-48(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-48(%ebp), %edx
	movl	-52(%ebp), %eax
	movl	%eax, 8(%edx)
.L112:
	movl	-20(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -24(%ebp)
	movl	-20(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-24(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-12(%ebp), %edx
	movl	-32(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-12(%ebp), %edx
	movl	-20(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-12(%ebp), %edx
	movl	-24(%ebp), %eax
	movl	%eax, 8(%edx)
	movl	-32(%ebp), %eax
	movl	-12(%ebp), %edx
	addl	%eax, %edx
	movl	-32(%ebp), %eax
	movl	%eax, (%edx)
	jmp	.L109
.L111:
	movl	-36(%ebp), %edx
	leal	-32(%ebp), %eax
	addl	%edx, (%eax)
	movl	-12(%ebp), %edx
	movl	-32(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	8(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	%eax, 44(%edx)
.L109:
	movl	-16(%ebp), %eax
	movl	%eax, -12(%ebp)
	testl	%eax, %eax
	jne	.L107
.L105:
	movl	-4(%ebp), %edx
	leal	-4(%ebp), %eax
	addl	$4, (%eax)
	cmpl	-8(%ebp), %edx
	jne	.L103
	jmp	.L101
.L102:
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z17malloc_init_stateP12malloc_state
.L101:
	leave
	ret
	.size	_Z18malloc_consolidateP12malloc_state, .-_Z18malloc_consolidateP12malloc_state
	.align 2
.globl realloc
	.type	realloc, @function
realloc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$104, %esp
	movl	$av_, -4(%ebp)
	cmpl	$0, 8(%ebp)
	jne	.L118
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -84(%ebp)
	jmp	.L117
.L118:
	cmpl	$-33, 12(%ebp)
	jbe	.L119
	movl	$0, -84(%ebp)
	jmp	.L117
.L119:
	movl	12(%ebp), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L120
	movl	12(%ebp), %eax
	addl	$11, %eax
	movl	%eax, -88(%ebp)
	andl	$-8, -88(%ebp)
	jmp	.L121
.L120:
	movl	$16, -88(%ebp)
.L121:
	movl	-88(%ebp), %eax
	movl	%eax, -8(%ebp)
	movl	8(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -12(%ebp)
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -16(%ebp)
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	jne	.L122
	movl	-16(%ebp), %eax
	cmpl	-8(%ebp), %eax
	jb	.L123
	movl	-12(%ebp), %eax
	movl	%eax, -20(%ebp)
	movl	-16(%ebp), %eax
	movl	%eax, -24(%ebp)
	jmp	.L124
.L123:
	movl	-16(%ebp), %eax
	addl	-12(%ebp), %eax
	movl	%eax, -32(%ebp)
	movl	-4(%ebp), %edx
	movl	-32(%ebp), %eax
	cmpl	44(%edx), %eax
	jne	.L125
	movl	-32(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	addl	-16(%ebp), %eax
	movl	%eax, -24(%ebp)
	movl	-24(%ebp), %edx
	movl	-8(%ebp), %eax
	addl	$16, %eax
	cmpl	%eax, %edx
	jb	.L125
	movl	-12(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	orl	-8(%ebp), %eax
	movl	%eax, 4(%edx)
	movl	-4(%ebp), %edx
	movl	-8(%ebp), %eax
	addl	-12(%ebp), %eax
	movl	%eax, 44(%edx)
	movl	-4(%ebp), %eax
	movl	44(%eax), %ecx
	movl	-8(%ebp), %edx
	movl	-24(%ebp), %eax
	subl	%edx, %eax
	orl	$1, %eax
	movl	%eax, 4(%ecx)
	movl	-12(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -84(%ebp)
	jmp	.L117
.L125:
	movl	-4(%ebp), %edx
	movl	-32(%ebp), %eax
	cmpl	44(%edx), %eax
	je	.L127
	movl	-32(%ebp), %eax
	movl	4(%eax), %edx
	andl	$-2, %edx
	movl	-32(%ebp), %eax
	movzbl	4(%edx,%eax), %eax
	xorl	$1, %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L127
	movl	-32(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	addl	-16(%ebp), %eax
	movl	%eax, -24(%ebp)
	movl	-24(%ebp), %eax
	cmpl	-8(%ebp), %eax
	jb	.L127
	movl	-12(%ebp), %eax
	movl	%eax, -20(%ebp)
	movl	-32(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -48(%ebp)
	movl	-32(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -44(%ebp)
	movl	-48(%ebp), %edx
	movl	-44(%ebp), %eax
	movl	%eax, 12(%edx)
	movl	-44(%ebp), %edx
	movl	-48(%ebp), %eax
	movl	%eax, 8(%edx)
	jmp	.L124
.L127:
	movl	-8(%ebp), %eax
	subl	$7, %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -28(%ebp)
	cmpl	$0, -28(%ebp)
	jne	.L129
	movl	$0, -84(%ebp)
	jmp	.L117
.L129:
	movl	-28(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -20(%ebp)
	movl	-20(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -24(%ebp)
	movl	-20(%ebp), %eax
	cmpl	-32(%ebp), %eax
	jne	.L130
	movl	-16(%ebp), %eax
	leal	-24(%ebp), %edx
	addl	%eax, (%edx)
	movl	-12(%ebp), %eax
	movl	%eax, -20(%ebp)
	jmp	.L124
.L130:
	movl	-16(%ebp), %eax
	subl	$4, %eax
	movl	%eax, -52(%ebp)
	movl	8(%ebp), %eax
	movl	%eax, -60(%ebp)
	movl	-28(%ebp), %eax
	movl	%eax, -64(%ebp)
	movl	-52(%ebp), %eax
	shrl	$2, %eax
	movl	%eax, -56(%ebp)
	cmpl	$9, -56(%ebp)
	jbe	.L132
	movl	-60(%ebp), %eax
	movl	%eax, -68(%ebp)
	movl	-64(%ebp), %eax
	movl	%eax, -72(%ebp)
	movl	-52(%ebp), %eax
	shrl	$2, %eax
	movl	%eax, -76(%ebp)
	cmpl	$7, -76(%ebp)
	ja	.L134
	movl	$0, -80(%ebp)
	jmp	.L135
.L134:
	movl	-76(%ebp), %eax
	decl	%eax
	shrl	$3, %eax
	movl	%eax, -80(%ebp)
	movl	-76(%ebp), %eax
	andl	$7, %eax
	movl	%eax, -76(%ebp)
.L135:
	cmpl	$7, -76(%ebp)
	ja	.L151
	movl	-76(%ebp), %eax
	sall	$2, %eax
	movl	.L149(%eax), %eax
	jmp	*%eax
	.section	.rodata
	.align 4
	.align 4
.L149:
	.long	.L138
	.long	.L147
	.long	.L146
	.long	.L145
	.long	.L144
	.long	.L143
	.long	.L142
	.long	.L141
	.text
.L138:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L141:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L142:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L143:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L144:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L145:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L146:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
.L147:
	movl	-72(%ebp), %eax
	movl	%eax, %ecx
	movl	-68(%ebp), %eax
	movl	%eax, %edx
	leal	-68(%ebp), %eax
	addl	$4, (%eax)
	movl	(%edx), %eax
	movl	%eax, (%ecx)
	leal	-72(%ebp), %eax
	addl	$4, (%eax)
	cmpl	$0, -80(%ebp)
	jg	.L148
	jmp	.L151
.L148:
	leal	-80(%ebp), %eax
	decl	(%eax)
	jmp	.L138
.L132:
	movl	-64(%ebp), %edx
	movl	-60(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	movl	-64(%ebp), %edx
	addl	$4, %edx
	movl	-60(%ebp), %eax
	addl	$4, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	movl	-64(%ebp), %edx
	addl	$8, %edx
	movl	-60(%ebp), %eax
	addl	$8, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	cmpl	$4, -56(%ebp)
	jbe	.L151
	movl	-64(%ebp), %edx
	addl	$12, %edx
	movl	-60(%ebp), %eax
	addl	$12, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	movl	-64(%ebp), %edx
	addl	$16, %edx
	movl	-60(%ebp), %eax
	addl	$16, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	cmpl	$6, -56(%ebp)
	jbe	.L151
	movl	-64(%ebp), %edx
	addl	$20, %edx
	movl	-60(%ebp), %eax
	addl	$20, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	movl	-64(%ebp), %edx
	addl	$24, %edx
	movl	-60(%ebp), %eax
	addl	$24, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	cmpl	$8, -56(%ebp)
	jbe	.L151
	movl	-64(%ebp), %edx
	addl	$28, %edx
	movl	-60(%ebp), %eax
	addl	$28, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
	movl	-64(%ebp), %edx
	addl	$32, %edx
	movl	-60(%ebp), %eax
	addl	$32, %eax
	movl	(%eax), %eax
	movl	%eax, (%edx)
.L151:
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	free
	movl	-20(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -84(%ebp)
	jmp	.L117
.L124:
	movl	-8(%ebp), %eax
	movl	-24(%ebp), %edx
	subl	%eax, %edx
	movl	%edx, %eax
	movl	%eax, -40(%ebp)
	cmpl	$15, -40(%ebp)
	ja	.L155
	movl	-20(%ebp), %edx
	movl	-20(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	orl	-24(%ebp), %eax
	movl	%eax, 4(%edx)
	movl	-24(%ebp), %eax
	movl	-20(%ebp), %edx
	addl	%eax, %edx
	movl	-24(%ebp), %eax
	addl	-20(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	jmp	.L156
.L155:
	movl	-8(%ebp), %eax
	addl	-20(%ebp), %eax
	movl	%eax, -36(%ebp)
	movl	-20(%ebp), %edx
	movl	-20(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	orl	-8(%ebp), %eax
	movl	%eax, 4(%edx)
	movl	-36(%ebp), %edx
	movl	-40(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-40(%ebp), %eax
	movl	-36(%ebp), %edx
	addl	%eax, %edx
	movl	-40(%ebp), %eax
	addl	-36(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, (%esp)
	call	free
.L156:
	movl	-20(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -84(%ebp)
	jmp	.L117
.L122:
	movl	$0, -84(%ebp)
.L117:
	movl	-84(%ebp), %eax
	leave
	ret
	.size	realloc, .-realloc
	.align 2
.globl memalign
	.type	memalign, @function
memalign:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$56, %esp
	cmpl	$8, 8(%ebp)
	ja	.L159
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -48(%ebp)
	jmp	.L158
.L159:
	cmpl	$15, 8(%ebp)
	ja	.L160
	movl	$16, 8(%ebp)
.L160:
	movl	8(%ebp), %eax
	decl	%eax
	andl	8(%ebp), %eax
	testl	%eax, %eax
	je	.L161
	movl	$16, -44(%ebp)
.L162:
	movl	-44(%ebp), %eax
	cmpl	8(%ebp), %eax
	jb	.L164
	jmp	.L163
.L164:
	leal	-44(%ebp), %eax
	sall	(%eax)
	jmp	.L162
.L163:
	movl	-44(%ebp), %eax
	movl	%eax, 8(%ebp)
.L161:
	cmpl	$-33, 12(%ebp)
	jbe	.L165
	movl	$0, -48(%ebp)
	jmp	.L158
.L165:
	movl	12(%ebp), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L166
	movl	12(%ebp), %eax
	addl	$11, %eax
	movl	%eax, -52(%ebp)
	andl	$-8, -52(%ebp)
	jmp	.L167
.L166:
	movl	$16, -52(%ebp)
.L167:
	movl	-52(%ebp), %eax
	movl	%eax, -4(%ebp)
	movl	8(%ebp), %eax
	addl	-4(%ebp), %eax
	addl	$16, %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -8(%ebp)
	cmpl	$0, -8(%ebp)
	jne	.L168
	movl	$0, -48(%ebp)
	jmp	.L158
.L168:
	movl	-8(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -12(%ebp)
	movl	-8(%ebp), %eax
	movl	$0, %edx
	divl	8(%ebp)
	testl	%edx, %edx
	je	.L169
	movl	8(%ebp), %eax
	addl	-8(%ebp), %eax
	leal	-1(%eax), %edx
	movl	8(%ebp), %eax
	negl	%eax
	andl	%edx, %eax
	subl	$8, %eax
	movl	%eax, -16(%ebp)
	movl	-12(%ebp), %edx
	movl	-16(%ebp), %eax
	subl	%edx, %eax
	cmpl	$15, %eax
	ja	.L170
	movl	8(%ebp), %edx
	leal	-16(%ebp), %eax
	addl	%edx, (%eax)
.L170:
	movl	-16(%ebp), %eax
	movl	%eax, -20(%ebp)
	movl	-12(%ebp), %edx
	movl	-16(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -28(%ebp)
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	subl	-28(%ebp), %eax
	movl	%eax, -24(%ebp)
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	je	.L171
	movl	-20(%ebp), %ecx
	movl	-12(%ebp), %edx
	movl	-28(%ebp), %eax
	addl	(%edx), %eax
	movl	%eax, (%ecx)
	movl	-20(%ebp), %edx
	movl	-24(%ebp), %eax
	orl	$2, %eax
	movl	%eax, 4(%edx)
	movl	-20(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -48(%ebp)
	jmp	.L158
.L171:
	movl	-20(%ebp), %edx
	movl	-24(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-24(%ebp), %eax
	movl	-20(%ebp), %edx
	addl	%eax, %edx
	movl	-24(%ebp), %eax
	addl	-20(%ebp), %eax
	movl	4(%eax), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-12(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	orl	-28(%ebp), %eax
	movl	%eax, 4(%edx)
	movl	-12(%ebp), %eax
	addl	$8, %eax
	movl	%eax, (%esp)
	call	free
	movl	-20(%ebp), %eax
	movl	%eax, -12(%ebp)
.L169:
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	jne	.L172
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -40(%ebp)
	movl	-4(%ebp), %eax
	addl	$16, %eax
	cmpl	%eax, -40(%ebp)
	jbe	.L172
	movl	-4(%ebp), %edx
	movl	-40(%ebp), %eax
	subl	%edx, %eax
	movl	%eax, -36(%ebp)
	movl	-4(%ebp), %eax
	addl	-12(%ebp), %eax
	movl	%eax, -32(%ebp)
	movl	-32(%ebp), %edx
	movl	-36(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-12(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	4(%eax), %eax
	andl	$1, %eax
	orl	-4(%ebp), %eax
	movl	%eax, 4(%edx)
	movl	-32(%ebp), %eax
	addl	$8, %eax
	movl	%eax, (%esp)
	call	free
.L172:
	movl	-12(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -48(%ebp)
.L158:
	movl	-48(%ebp), %eax
	leave
	ret
	.size	memalign, .-memalign
	.align 2
.globl calloc
	.type	calloc, @function
calloc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$40, %esp
	movl	8(%ebp), %eax
	imull	12(%ebp), %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -20(%ebp)
	cmpl	$0, -20(%ebp)
	je	.L175
	movl	-20(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -4(%ebp)
	movl	-4(%ebp), %eax
	movl	4(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	jne	.L176
	movl	-20(%ebp), %eax
	movl	%eax, -16(%ebp)
	movl	-4(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	subl	$4, %eax
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %eax
	shrl	$2, %eax
	movl	%eax, -12(%ebp)
	cmpl	$9, -12(%ebp)
	jbe	.L177
	movl	-16(%ebp), %eax
	movl	%eax, -24(%ebp)
	movl	-8(%ebp), %eax
	shrl	$2, %eax
	movl	%eax, -28(%ebp)
	cmpl	$7, -28(%ebp)
	ja	.L179
	movl	$0, -32(%ebp)
	jmp	.L180
.L179:
	movl	-28(%ebp), %eax
	decl	%eax
	shrl	$3, %eax
	movl	%eax, -32(%ebp)
	movl	-28(%ebp), %eax
	andl	$7, %eax
	movl	%eax, -28(%ebp)
.L180:
	cmpl	$7, -28(%ebp)
	ja	.L175
	movl	-28(%ebp), %eax
	sall	$2, %eax
	movl	.L194(%eax), %eax
	jmp	*%eax
	.section	.rodata
	.align 4
	.align 4
.L194:
	.long	.L183
	.long	.L192
	.long	.L191
	.long	.L190
	.long	.L189
	.long	.L188
	.long	.L187
	.long	.L186
	.text
.L183:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L186:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L187:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L188:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L189:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L190:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L191:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
.L192:
	movl	-24(%ebp), %eax
	movl	$0, (%eax)
	leal	-24(%ebp), %eax
	addl	$4, (%eax)
	cmpl	$0, -32(%ebp)
	jg	.L193
	jmp	.L175
.L193:
	leal	-32(%ebp), %eax
	decl	(%eax)
	jmp	.L183
.L177:
	movl	-16(%ebp), %eax
	movl	$0, (%eax)
	movl	-16(%ebp), %eax
	addl	$4, %eax
	movl	$0, (%eax)
	movl	-16(%ebp), %eax
	addl	$8, %eax
	movl	$0, (%eax)
	cmpl	$4, -12(%ebp)
	jbe	.L175
	movl	-16(%ebp), %eax
	addl	$12, %eax
	movl	$0, (%eax)
	movl	-16(%ebp), %eax
	addl	$16, %eax
	movl	$0, (%eax)
	cmpl	$6, -12(%ebp)
	jbe	.L175
	movl	-16(%ebp), %eax
	addl	$20, %eax
	movl	$0, (%eax)
	movl	-16(%ebp), %eax
	addl	$24, %eax
	movl	$0, (%eax)
	cmpl	$8, -12(%ebp)
	jbe	.L175
	movl	-16(%ebp), %eax
	addl	$28, %eax
	movl	$0, (%eax)
	movl	-16(%ebp), %eax
	addl	$32, %eax
	movl	$0, (%eax)
	jmp	.L175
.L176:
	movl	-20(%ebp), %eax
	movl	%eax, -16(%ebp)
	movl	-4(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	subl	$8, %eax
	movl	%eax, -8(%ebp)
	movl	-16(%ebp), %eax
	movl	%eax, -32(%ebp)
	movl	-8(%ebp), %eax
	shrl	$2, %eax
	movl	%eax, -28(%ebp)
	cmpl	$7, -28(%ebp)
	ja	.L202
	movl	$0, -24(%ebp)
	jmp	.L203
.L202:
	movl	-28(%ebp), %eax
	decl	%eax
	shrl	$3, %eax
	movl	%eax, -24(%ebp)
	movl	-28(%ebp), %eax
	andl	$7, %eax
	movl	%eax, -28(%ebp)
.L203:
	cmpl	$7, -28(%ebp)
	ja	.L175
	movl	-28(%ebp), %eax
	sall	$2, %eax
	movl	.L217(%eax), %eax
	jmp	*%eax
	.section	.rodata
	.align 4
	.align 4
.L217:
	.long	.L206
	.long	.L215
	.long	.L214
	.long	.L213
	.long	.L212
	.long	.L211
	.long	.L210
	.long	.L209
	.text
.L206:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L209:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L210:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L211:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L212:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L213:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L214:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
.L215:
	movl	-32(%ebp), %eax
	movl	$0, (%eax)
	leal	-32(%ebp), %eax
	addl	$4, (%eax)
	cmpl	$0, -24(%ebp)
	jg	.L216
	jmp	.L175
.L216:
	leal	-24(%ebp), %eax
	decl	(%eax)
	jmp	.L206
.L175:
	movl	-20(%ebp), %eax
	leave
	ret
	.size	calloc, .-calloc
	.align 2
.globl cfree
	.type	cfree, @function
cfree:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	free
	leave
	ret
	.size	cfree, .-cfree
	.align 2
.globl independent_calloc
	.type	independent_calloc, @function
independent_calloc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	12(%ebp), %eax
	movl	%eax, -4(%ebp)
	movl	16(%ebp), %eax
	movl	%eax, 12(%esp)
	movl	$3, 8(%esp)
	leal	-4(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z6iALLOcjPjiPPv
	leave
	ret
	.size	independent_calloc, .-independent_calloc
	.align 2
.globl independent_comalloc
	.type	independent_comalloc, @function
independent_comalloc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	16(%ebp), %eax
	movl	%eax, 12(%esp)
	movl	$0, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z6iALLOcjPjiPPv
	leave
	ret
	.size	independent_comalloc, .-independent_comalloc
	.align 2
	.type	_Z6iALLOcjPjiPPv, @function
_Z6iALLOcjPjiPPv:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$88, %esp
	movl	$av_, -4(%ebp)
	movl	-4(%ebp), %eax
	cmpl	$0, (%eax)
	jne	.L223
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
.L223:
	cmpl	$0, 20(%ebp)
	je	.L224
	cmpl	$0, 8(%ebp)
	jne	.L225
	movl	20(%ebp), %eax
	movl	%eax, -64(%ebp)
	jmp	.L222
.L225:
	movl	20(%ebp), %eax
	movl	%eax, -32(%ebp)
	movl	$0, -16(%ebp)
	jmp	.L226
.L224:
	cmpl	$0, 8(%ebp)
	jne	.L227
	movl	$0, (%esp)
	call	malloc
	movl	%eax, -64(%ebp)
	jmp	.L222
.L227:
	movl	$0, -32(%ebp)
	movl	8(%ebp), %eax
	sall	$2, %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L228
	movl	8(%ebp), %eax
	sall	$2, %eax
	addl	$11, %eax
	movl	%eax, -68(%ebp)
	andl	$-8, -68(%ebp)
	jmp	.L229
.L228:
	movl	$16, -68(%ebp)
.L229:
	movl	-68(%ebp), %eax
	movl	%eax, -16(%ebp)
.L226:
	movl	16(%ebp), %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L230
	movl	12(%ebp), %eax
	movl	(%eax), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L231
	movl	12(%ebp), %eax
	movl	(%eax), %eax
	addl	$11, %eax
	movl	%eax, -72(%ebp)
	andl	$-8, -72(%ebp)
	jmp	.L232
.L231:
	movl	$16, -72(%ebp)
.L232:
	movl	-72(%ebp), %edx
	movl	%edx, -8(%ebp)
	movl	8(%ebp), %eax
	imull	-8(%ebp), %eax
	movl	%eax, -12(%ebp)
	jmp	.L233
.L230:
	movl	$0, -8(%ebp)
	movl	$0, -12(%ebp)
	movl	$0, -48(%ebp)
.L234:
	movl	-48(%ebp), %eax
	cmpl	8(%ebp), %eax
	jne	.L237
	jmp	.L233
.L237:
	movl	-48(%ebp), %eax
	leal	0(,%eax,4), %edx
	movl	12(%ebp), %eax
	movl	(%eax,%edx), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L238
	movl	-48(%ebp), %eax
	leal	0(,%eax,4), %edx
	movl	12(%ebp), %eax
	movl	(%eax,%edx), %eax
	addl	$11, %eax
	andl	$-8, %eax
	movl	-12(%ebp), %edx
	addl	%eax, %edx
	movl	%edx, -76(%ebp)
	jmp	.L239
.L238:
	movl	-12(%ebp), %eax
	addl	$16, %eax
	movl	%eax, -76(%ebp)
.L239:
	movl	-76(%ebp), %edx
	movl	%edx, -12(%ebp)
	leal	-48(%ebp), %eax
	incl	(%eax)
	jmp	.L234
.L233:
	movl	-16(%ebp), %eax
	addl	-12(%ebp), %eax
	subl	$7, %eax
	movl	%eax, -44(%ebp)
	movl	-4(%ebp), %eax
	movl	852(%eax), %eax
	movl	%eax, -40(%ebp)
	movl	-4(%ebp), %eax
	movl	$0, 852(%eax)
	movl	-44(%ebp), %eax
	movl	%eax, (%esp)
	call	malloc
	movl	%eax, -20(%ebp)
	movl	-4(%ebp), %edx
	movl	-40(%ebp), %eax
	movl	%eax, 852(%edx)
	cmpl	$0, -20(%ebp)
	jne	.L240
	movl	$0, -64(%ebp)
	jmp	.L222
.L240:
	movl	-20(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -24(%ebp)
	movl	-24(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -28(%ebp)
	movl	16(%ebp), %eax
	andl	$2, %eax
	testl	%eax, %eax
	je	.L241
	movl	-20(%ebp), %eax
	movl	%eax, -52(%ebp)
	movl	-16(%ebp), %edx
	movl	-28(%ebp), %eax
	subl	%edx, %eax
	subl	$4, %eax
	shrl	$2, %eax
	movl	%eax, -56(%ebp)
	cmpl	$7, -56(%ebp)
	ja	.L243
	movl	$0, -60(%ebp)
	jmp	.L244
.L243:
	movl	-56(%ebp), %eax
	decl	%eax
	shrl	$3, %eax
	movl	%eax, -60(%ebp)
	movl	-56(%ebp), %eax
	andl	$7, %eax
	movl	%eax, -56(%ebp)
.L244:
	cmpl	$7, -56(%ebp)
	ja	.L241
	movl	-56(%ebp), %eax
	sall	$2, %eax
	movl	.L258(%eax), %eax
	jmp	*%eax
	.section	.rodata
	.align 4
	.align 4
.L258:
	.long	.L247
	.long	.L256
	.long	.L255
	.long	.L254
	.long	.L253
	.long	.L252
	.long	.L251
	.long	.L250
	.text
.L247:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L250:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L251:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L252:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L253:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L254:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L255:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
.L256:
	movl	-52(%ebp), %eax
	movl	$0, (%eax)
	leal	-52(%ebp), %eax
	addl	$4, (%eax)
	cmpl	$0, -60(%ebp)
	jg	.L257
	jmp	.L241
.L257:
	leal	-60(%ebp), %eax
	decl	(%eax)
	jmp	.L247
.L241:
	cmpl	$0, -32(%ebp)
	jne	.L260
	movl	-12(%ebp), %eax
	addl	-24(%ebp), %eax
	movl	%eax, -36(%ebp)
	movl	-36(%ebp), %eax
	addl	$8, %eax
	movl	%eax, -32(%ebp)
	movl	-36(%ebp), %ecx
	movl	-12(%ebp), %edx
	movl	-28(%ebp), %eax
	subl	%edx, %eax
	orl	$1, %eax
	movl	%eax, 4(%ecx)
	movl	-12(%ebp), %eax
	movl	%eax, -28(%ebp)
.L260:
	movl	$0, -48(%ebp)
.L261:
	movl	-48(%ebp), %eax
	leal	0(,%eax,4), %ecx
	movl	-32(%ebp), %edx
	movl	-24(%ebp), %eax
	addl	$8, %eax
	movl	%eax, (%edx,%ecx)
	movl	8(%ebp), %eax
	decl	%eax
	cmpl	%eax, -48(%ebp)
	je	.L264
	cmpl	$0, -8(%ebp)
	je	.L265
	movl	-8(%ebp), %eax
	movl	%eax, -44(%ebp)
	jmp	.L266
.L265:
	movl	-48(%ebp), %eax
	leal	0(,%eax,4), %edx
	movl	12(%ebp), %eax
	movl	(%eax,%edx), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L267
	movl	-48(%ebp), %eax
	leal	0(,%eax,4), %edx
	movl	12(%ebp), %eax
	movl	(%eax,%edx), %edx
	addl	$11, %edx
	movl	%edx, -80(%ebp)
	andl	$-8, -80(%ebp)
	jmp	.L268
.L267:
	movl	$16, -80(%ebp)
.L268:
	movl	-80(%ebp), %eax
	movl	%eax, -44(%ebp)
.L266:
	movl	-44(%ebp), %edx
	leal	-28(%ebp), %eax
	subl	%edx, (%eax)
	movl	-24(%ebp), %edx
	movl	-44(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	movl	-44(%ebp), %edx
	leal	-24(%ebp), %eax
	addl	%edx, (%eax)
	jmp	.L263
.L264:
	movl	-24(%ebp), %edx
	movl	-28(%ebp), %eax
	orl	$1, %eax
	movl	%eax, 4(%edx)
	jmp	.L262
.L263:
	leal	-48(%ebp), %eax
	incl	(%eax)
	jmp	.L261
.L262:
	movl	-32(%ebp), %eax
	movl	%eax, -64(%ebp)
.L222:
	movl	-64(%ebp), %eax
	leave
	ret
	.size	_Z6iALLOcjPjiPPv, .-_Z6iALLOcjPjiPPv
	.align 2
.globl valloc
	.type	valloc, @function
valloc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	$av_, -4(%ebp)
	movl	-4(%ebp), %eax
	cmpl	$0, (%eax)
	jne	.L271
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
.L271:
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	860(%eax), %eax
	movl	%eax, (%esp)
	call	memalign
	leave
	ret
	.size	valloc, .-valloc
	.align 2
.globl pvalloc
	.type	pvalloc, @function
pvalloc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	$av_, -4(%ebp)
	movl	-4(%ebp), %eax
	cmpl	$0, (%eax)
	jne	.L273
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
.L273:
	movl	-4(%ebp), %eax
	movl	860(%eax), %eax
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %eax
	addl	8(%ebp), %eax
	leal	-1(%eax), %edx
	movl	-8(%ebp), %eax
	decl	%eax
	notl	%eax
	andl	%edx, %eax
	movl	%eax, 4(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	memalign
	leave
	ret
	.size	pvalloc, .-pvalloc
	.align 2
.globl malloc_trim
	.type	malloc_trim, @function
malloc_trim:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	$av_, -4(%ebp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
	movl	$0, %eax
	leave
	ret
	.size	malloc_trim, .-malloc_trim
	.align 2
.globl malloc_usable_size
	.type	malloc_usable_size, @function
malloc_usable_size:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	cmpl	$0, 8(%ebp)
	je	.L276
	movl	8(%ebp), %eax
	subl	$8, %eax
	movl	%eax, -4(%ebp)
	movl	-4(%ebp), %eax
	movl	4(%eax), %eax
	andl	$2, %eax
	testl	%eax, %eax
	je	.L277
	movl	-4(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	subl	$8, %eax
	movl	%eax, -8(%ebp)
	jmp	.L275
.L277:
	movl	-4(%ebp), %eax
	movl	4(%eax), %edx
	andl	$-2, %edx
	movl	-4(%ebp), %eax
	movl	4(%edx,%eax), %eax
	andl	$1, %eax
	testb	%al, %al
	je	.L276
	movl	-4(%ebp), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	subl	$4, %eax
	movl	%eax, -8(%ebp)
	jmp	.L275
.L276:
	movl	$0, -8(%ebp)
.L275:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	malloc_usable_size, .-malloc_usable_size
	.align 2
.globl mallinfo
	.type	mallinfo, @function
mallinfo:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$40, %esp
	movl	$av_, -4(%ebp)
	movl	-4(%ebp), %eax
	cmpl	$0, 44(%eax)
	jne	.L281
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
.L281:
	movl	-4(%ebp), %eax
	movl	44(%eax), %eax
	movl	4(%eax), %eax
	andl	$-4, %eax
	movl	%eax, -20(%ebp)
	movl	$1, -28(%ebp)
	movl	$0, -32(%ebp)
	movl	$0, -24(%ebp)
	movl	$0, -8(%ebp)
.L282:
	cmpl	$9, -8(%ebp)
	jbe	.L285
	jmp	.L283
.L285:
	movl	-4(%ebp), %eax
	movl	-8(%ebp), %edx
	movl	4(%eax,%edx,4), %eax
	movl	%eax, -16(%ebp)
.L286:
	cmpl	$0, -16(%ebp)
	jne	.L289
	jmp	.L284
.L289:
	leal	-32(%ebp), %eax
	incl	(%eax)
	movl	-16(%ebp), %eax
	movl	4(%eax), %edx
	andl	$-4, %edx
	leal	-24(%ebp), %eax
	addl	%edx, (%eax)
	movl	-16(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, -16(%ebp)
	jmp	.L286
.L284:
	leal	-8(%ebp), %eax
	incl	(%eax)
	jmp	.L282
.L283:
	movl	-24(%ebp), %edx
	leal	-20(%ebp), %eax
	addl	%edx, (%eax)
	movl	$1, -8(%ebp)
.L290:
	cmpl	$95, -8(%ebp)
	jle	.L293
	jmp	.L291
.L293:
	movl	-8(%ebp), %eax
	sall	$3, %eax
	addl	-4(%ebp), %eax
	addl	$44, %eax
	movl	%eax, -12(%ebp)
	movl	-12(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -16(%ebp)
.L294:
	movl	-16(%ebp), %eax
	cmpl	-12(%ebp), %eax
	jne	.L297
	jmp	.L292
.L297:
	leal	-28(%ebp), %eax
	incl	(%eax)
	movl	-16(%ebp), %eax
	movl	4(%eax), %edx
	andl	$-4, %edx
	leal	-20(%ebp), %eax
	addl	%edx, (%eax)
	movl	-16(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -16(%ebp)
	jmp	.L294
.L292:
	leal	-8(%ebp), %eax
	incl	(%eax)
	jmp	.L290
.L291:
	movl	-32(%ebp), %eax
	movl	8(%ebp), %edx
	movl	%eax, 8(%edx)
	movl	-28(%ebp), %eax
	movl	8(%ebp), %edx
	movl	%eax, 4(%edx)
	movl	-20(%ebp), %eax
	movl	8(%ebp), %edx
	movl	%eax, 32(%edx)
	movl	-4(%ebp), %eax
	movl	-20(%ebp), %edx
	movl	872(%eax), %eax
	subl	%edx, %eax
	movl	8(%ebp), %edx
	movl	%eax, 28(%edx)
	movl	-4(%ebp), %eax
	movl	872(%eax), %eax
	movl	8(%ebp), %edx
	movl	%eax, (%edx)
	movl	-4(%ebp), %eax
	movl	848(%eax), %eax
	movl	8(%ebp), %edx
	movl	%eax, 12(%edx)
	movl	-4(%ebp), %eax
	movl	868(%eax), %eax
	movl	8(%ebp), %edx
	movl	%eax, 16(%edx)
	movl	-24(%ebp), %eax
	movl	8(%ebp), %edx
	movl	%eax, 24(%edx)
	movl	-4(%ebp), %eax
	movl	44(%eax), %edx
	movl	$-4, %eax
	andl	4(%edx), %eax
	movl	8(%ebp), %edx
	movl	%eax, 36(%edx)
	movl	-4(%ebp), %eax
	movl	884(%eax), %eax
	movl	8(%ebp), %edx
	movl	%eax, 20(%edx)
	movl	8(%ebp), %eax
	leave
	ret	$4
	.size	mallinfo, .-mallinfo
	.align 2
.globl malloc_stats
	.type	malloc_stats, @function
malloc_stats:
	pushl	%ebp
	movl	%esp, %ebp
	leave
	ret
	.size	malloc_stats, .-malloc_stats
	.align 2
.globl mallopt
	.type	mallopt, @function
mallopt:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$40, %esp
	movl	$av_, -4(%ebp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_Z18malloc_consolidateP12malloc_state
	movl	8(%ebp), %eax
	addl	$4, %eax
	movl	%eax, -24(%ebp)
	cmpl	$5, -24(%ebp)
	ja	.L313
	movl	-24(%ebp), %edx
	movl	.L314(,%edx,4), %eax
	jmp	*%eax
	.section	.rodata
	.align 4
	.align 4
.L314:
	.long	.L311
	.long	.L310
	.long	.L309
	.long	.L308
	.long	.L313
	.long	.L301
	.text
.L301:
	cmpl	$0, 12(%ebp)
	js	.L302
	cmpl	$80, 12(%ebp)
	jg	.L302
	movl	-4(%ebp), %eax
	movl	%eax, -12(%ebp)
	movl	-4(%ebp), %eax
	movl	(%eax), %eax
	andl	$3, %eax
	movl	%eax, -16(%ebp)
	cmpl	$0, 12(%ebp)
	je	.L303
	movl	12(%ebp), %eax
	addl	$11, %eax
	cmpl	$15, %eax
	jbe	.L305
	movl	12(%ebp), %edx
	addl	$11, %edx
	movl	%edx, -20(%ebp)
	andl	$-8, -20(%ebp)
	movl	-16(%ebp), %eax
	orl	%eax, -20(%ebp)
	jmp	.L304
.L305:
	movl	-16(%ebp), %edx
	orl	$16, %edx
	movl	%edx, -20(%ebp)
	jmp	.L304
.L303:
	movl	-16(%ebp), %eax
	orl	$8, %eax
	movl	%eax, -20(%ebp)
.L304:
	movl	-20(%ebp), %eax
	movl	-12(%ebp), %edx
	movl	%eax, (%edx)
	movl	$1, -8(%ebp)
	jmp	.L299
.L302:
	movl	$0, -8(%ebp)
	jmp	.L299
.L308:
	movl	-4(%ebp), %edx
	movl	12(%ebp), %eax
	movl	%eax, 836(%edx)
	movl	$1, -8(%ebp)
	jmp	.L299
.L309:
	movl	-4(%ebp), %edx
	movl	12(%ebp), %eax
	movl	%eax, 840(%edx)
	movl	$1, -8(%ebp)
	jmp	.L299
.L310:
	movl	-4(%ebp), %edx
	movl	12(%ebp), %eax
	movl	%eax, 844(%edx)
	movl	$1, -8(%ebp)
	jmp	.L299
.L311:
	cmpl	$0, 12(%ebp)
	je	.L312
	movl	$0, -8(%ebp)
	jmp	.L299
.L312:
	movl	-4(%ebp), %edx
	movl	12(%ebp), %eax
	movl	%eax, 852(%edx)
	movl	$1, -8(%ebp)
	jmp	.L299
.L313:
	movl	$0, -8(%ebp)
.L299:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	mallopt, .-mallopt
	.section	.note.GNU-stack,"",@progbits
	.ident	"GCC: (GNU) 3.3.5 (Debian 1:3.3.5-8ubuntu2)"
