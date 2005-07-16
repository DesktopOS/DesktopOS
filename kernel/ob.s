	.file	"ob.cpp"
.globl obRoot
	.bss
	.align 4
	.type	obRoot, @object
	.size	obRoot, 4
obRoot:
	.zero	4
.globl obNextId
	.align 4
	.type	obNextId, @object
	.size	obNextId, 4
obNextId:
	.zero	4
	.section	.rodata
.LC0:
	.string	"/"
	.text
	.align 2
.globl _ZN6Kernel2Ob11GetFullPathEPcS1_
	.type	_ZN6Kernel2Ob11GetFullPathEPcS1_, @function
_ZN6Kernel2Ob11GetFullPathEPcS1_:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	cmpb	$47, (%eax)
	jne	.L2
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	jmp	.L1
.L2:
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetCurrentDirectoryEPc
	movl	$.LC0, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	ConcatenateString
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	ConcatenateString
.L1:
	leave
	ret
	.size	_ZN6Kernel2Ob11GetFullPathEPcS1_, .-_ZN6Kernel2Ob11GetFullPathEPcS1_
	.align 2
.globl _ZN6Kernel2Ob12GetNextChildEjPNS_10ObjectInfoE
	.type	_ZN6Kernel2Ob12GetNextChildEjPNS_10ObjectInfoE, @function
_ZN6Kernel2Ob12GetNextChildEjPNS_10ObjectInfoE:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%esi
	pushl	%ebx
	subl	$32, %esp
	call	GetCurrentProcess
	movl	568(%eax), %eax
	movl	%eax, -16(%ebp)
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList5ResetEv
.L5:
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList11CurrentItemEv
	movl	%eax, -12(%ebp)
	testl	%eax, %eax
	jne	.L7
	jmp	.L6
.L7:
	movl	-12(%ebp), %eax
	movl	16(%eax), %eax
	cmpl	8(%ebp), %eax
	jne	.L8
	movl	-12(%ebp), %eax
	cmpl	$0, 8(%eax)
	jne	.L9
	movl	-12(%ebp), %esi
	movl	$8, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	-12(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel14ObjectIteratorC1EPNS_6ObjectE
	movl	%ebx, 8(%esi)
.L9:
	movl	$0, 4(%esp)
	movl	-12(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel14ObjectIterator12GetNextChildEb
	movl	%eax, -20(%ebp)
	cmpl	$0, -20(%ebp)
	jne	.L10
	movl	$0, -24(%ebp)
	jmp	.L4
.L10:
	movl	-20(%ebp), %eax
	addl	$32, %eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	12(%ebp), %edx
	movl	-20(%ebp), %eax
	movl	300(%eax), %eax
	movl	%eax, 256(%edx)
	movl	$1, -24(%ebp)
	jmp	.L4
.L8:
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList4NextEv
	jmp	.L5
.L6:
	movl	$0, -24(%ebp)
.L4:
	movl	-24(%ebp), %eax
	addl	$32, %esp
	popl	%ebx
	popl	%esi
	leave
	ret
	.size	_ZN6Kernel2Ob12GetNextChildEjPNS_10ObjectInfoE, .-_ZN6Kernel2Ob12GetNextChildEjPNS_10ObjectInfoE
	.section	.rodata
.LC1:
	.string	""
	.text
	.align 2
.globl _ZN6Kernel2Ob10InitializeEv
	.type	_ZN6Kernel2Ob10InitializeEv, @function
_ZN6Kernel2Ob10InitializeEv:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$20, %esp
	movl	$0, obNextId
	movl	$308, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	$.LC1, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel6ObjectC1EPc
	movl	%ebx, obRoot
	addl	$20, %esp
	popl	%ebx
	leave
	ret
	.size	_ZN6Kernel2Ob10InitializeEv, .-_ZN6Kernel2Ob10InitializeEv
	.align 2
.globl _ZN6Kernel2Ob5ResetEj
	.type	_ZN6Kernel2Ob5ResetEj, @function
_ZN6Kernel2Ob5ResetEj:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%esi
	pushl	%ebx
	subl	$16, %esp
	call	GetCurrentProcess
	movl	568(%eax), %eax
	movl	%eax, -16(%ebp)
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList5ResetEv
.L13:
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList11CurrentItemEv
	movl	%eax, -12(%ebp)
	testl	%eax, %eax
	jne	.L15
	jmp	.L12
.L15:
	movl	-12(%ebp), %eax
	movl	16(%eax), %eax
	cmpl	8(%ebp), %eax
	jne	.L16
	movl	-12(%ebp), %eax
	cmpl	$0, 8(%eax)
	jne	.L17
	movl	-12(%ebp), %esi
	movl	$8, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	-12(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel14ObjectIteratorC1EPNS_6ObjectE
	movl	%ebx, 8(%esi)
	jmp	.L12
.L17:
	movl	-12(%ebp), %eax
	movl	8(%eax), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel14ObjectIterator5ResetEv
	jmp	.L12
.L16:
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList4NextEv
	jmp	.L13
.L12:
	addl	$16, %esp
	popl	%ebx
	popl	%esi
	leave
	ret
	.size	_ZN6Kernel2Ob5ResetEj, .-_ZN6Kernel2Ob5ResetEj
	.align 2
.globl _ZN6Kernel2Ob9ParsePathEPcS1_b
	.type	_ZN6Kernel2Ob9ParsePathEPcS1_b, @function
_ZN6Kernel2Ob9ParsePathEPcS1_b:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$40, %esp
	movl	16(%ebp), %eax
	movb	%al, -1(%ebp)
	movl	$256, (%esp)
	call	_Znaj
	movl	%eax, -20(%ebp)
	movl	$0, -28(%ebp)
	movl	8(%ebp), %eax
	cmpb	$47, (%eax)
	jne	.L20
	movl	obRoot, %eax
	movl	%eax, -8(%ebp)
	movl	$1, -24(%ebp)
	jmp	.L21
.L20:
	call	GetCurrentProcess
	testl	%eax, %eax
	je	.L22
	call	GetCurrentProcess
	addl	$1121, %eax
	movl	$0, 4(%esp)
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob4OpenEPcb
	movl	%eax, -8(%ebp)
	jmp	.L23
.L22:
	movl	obRoot, %eax
	movl	%eax, -8(%ebp)
.L23:
	movl	$0, -24(%ebp)
.L21:
	nop
.L24:
	movl	-24(%ebp), %eax
	addl	8(%ebp), %eax
	movzbl	(%eax), %edx
	leal	-24(%ebp), %eax
	incl	(%eax)
	movb	%dl, -13(%ebp)
	testb	%dl, %dl
	jne	.L26
	jmp	.L25
.L26:
	cmpb	$47, -13(%ebp)
	jne	.L27
	movl	-28(%ebp), %eax
	addl	-20(%ebp), %eax
	movb	$0, (%eax)
	movl	-8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-20(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE
	movl	%eax, -12(%ebp)
	cmpl	$0, -12(%ebp)
	je	.L28
	movl	-12(%ebp), %eax
	movl	%eax, -8(%ebp)
	movl	-20(%ebp), %eax
	movb	$0, (%eax)
	movl	$0, -28(%ebp)
	jmp	.L24
.L28:
	cmpb	$0, -1(%ebp)
	je	.L30
	movl	-20(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	-24(%ebp), %eax
	addl	8(%ebp), %eax
	decl	%eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	ConcatenateString
	movl	-8(%ebp), %eax
	movl	%eax, -32(%ebp)
	jmp	.L19
.L30:
	movl	$0, -32(%ebp)
	jmp	.L19
.L27:
	movl	-28(%ebp), %eax
	movl	%eax, %edx
	addl	-20(%ebp), %edx
	movzbl	-13(%ebp), %eax
	movb	%al, (%edx)
	leal	-28(%ebp), %eax
	incl	(%eax)
	jmp	.L24
.L25:
	movl	-28(%ebp), %eax
	addl	-20(%ebp), %eax
	movb	$0, (%eax)
	movl	-20(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	-8(%ebp), %eax
	movl	%eax, -32(%ebp)
.L19:
	movl	-32(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob9ParsePathEPcS1_b, .-_ZN6Kernel2Ob9ParsePathEPcS1_b
	.align 2
.globl _ZN6Kernel2Ob6SearchEPcPNS_6ObjectE
	.type	_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE, @function
_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$40, %esp
	cmpl	$0, 12(%ebp)
	jne	.L33
	call	GetCurrentProcess
	testl	%eax, %eax
	je	.L34
	call	GetCurrentProcess
	addl	$1121, %eax
	movl	$0, 4(%esp)
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob4OpenEPcb
	movl	%eax, 12(%ebp)
	jmp	.L33
.L34:
	movl	obRoot, %eax
	movl	%eax, 12(%ebp)
.L33:
	movl	$8, (%esp)
	call	_Znwj
	movl	%eax, -16(%ebp)
	cmpl	$0, 12(%ebp)
	je	.L36
	movl	12(%ebp), %eax
	addl	$4, %eax
	movl	%eax, -20(%ebp)
	jmp	.L37
.L36:
	movl	$0, -20(%ebp)
.L37:
	movl	-20(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel12TreeIteratorC1EPNS_4TreeE
	movl	-16(%ebp), %eax
	movl	%eax, -8(%ebp)
.L38:
	movl	$0, 4(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel12TreeIterator12GetNextChildEb
	movl	%eax, -28(%ebp)
	cmpl	$0, -28(%ebp)
	je	.L41
	movl	-28(%ebp), %eax
	subl	$4, %eax
	movl	%eax, -24(%ebp)
	jmp	.L42
.L41:
	movl	$0, -24(%ebp)
.L42:
	movl	-24(%ebp), %eax
	movl	%eax, -4(%ebp)
	testl	%eax, %eax
	jne	.L40
	jmp	.L39
.L40:
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	addl	$32, %eax
	movl	%eax, (%esp)
	call	CompareString
	testb	%al, %al
	je	.L38
	movl	-4(%ebp), %eax
	movl	%eax, -12(%ebp)
	jmp	.L32
.L39:
	movl	$0, -12(%ebp)
.L32:
	movl	-12(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE, .-_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE
	.align 2
.globl _ZN6Kernel2Ob4OpenEPcb
	.type	_ZN6Kernel2Ob4OpenEPcb, @function
_ZN6Kernel2Ob4OpenEPcb:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$56, %esp
	movl	12(%ebp), %eax
	movb	%al, -1(%ebp)
	movl	$256, (%esp)
	call	_Znaj
	movl	%eax, -8(%ebp)
	movl	8(%ebp), %eax
	cmpb	$47, (%eax)
	jne	.L45
	movl	8(%ebp), %eax
	incl	%eax
	cmpb	$0, (%eax)
	jne	.L45
	movl	obRoot, %eax
	movl	%eax, -20(%ebp)
	jmp	.L44
.L45:
	movl	8(%ebp), %eax
	cmpb	$47, (%eax)
	je	.L46
	cmpb	$0, psHasFirstTaskRun
	je	.L46
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	call	GetCurrentProcess
	addl	$1121, %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	8(%ebp), %eax
	cmpb	$47, (%eax)
	jne	.L48
	movl	8(%ebp), %eax
	incl	%eax
	cmpb	$0, (%eax)
	jne	.L48
	jmp	.L47
.L48:
	movl	$.LC0, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	ConcatenateString
.L47:
	movl	-8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	ConcatenateString
.L46:
	movl	$0, 8(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob9ParsePathEPcS1_b
	movl	%eax, -12(%ebp)
	cmpl	$0, -12(%ebp)
	je	.L49
	movl	-12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE
	movl	%eax, -16(%ebp)
	cmpl	$0, -16(%ebp)
	je	.L49
	cmpb	$0, -1(%ebp)
	je	.L51
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object4WaitEv
.L51:
	movl	-16(%ebp), %eax
	movl	%eax, -20(%ebp)
	jmp	.L44
.L49:
	movl	$1, 8(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob9ParsePathEPcS1_b
	movl	%eax, -12(%ebp)
	cmpl	$0, -12(%ebp)
	je	.L52
	movl	-12(%ebp), %eax
	movl	(%eax), %edx
	addl	$4, %edx
	movl	$-1, 20(%esp)
	movl	$0, 16(%esp)
	movl	$0, 12(%esp)
	movl	$1, 8(%esp)
	movl	-8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-12(%ebp), %eax
	movl	%eax, (%esp)
	movl	(%edx), %eax
	call	*%eax
	movl	%eax, -16(%ebp)
	cmpl	$0, -16(%ebp)
	je	.L53
	cmpb	$0, -1(%ebp)
	je	.L53
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object4WaitEv
.L53:
	movl	-16(%ebp), %eax
	movl	%eax, -20(%ebp)
	jmp	.L44
.L52:
	movl	$0, -20(%ebp)
.L44:
	movl	-20(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob4OpenEPcb, .-_ZN6Kernel2Ob4OpenEPcb
	.align 2
.globl _ZN6Kernel2Ob15ChangeDirectoryEPc
	.type	_ZN6Kernel2Ob15ChangeDirectoryEPc, @function
_ZN6Kernel2Ob15ChangeDirectoryEPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	$1, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob4OpenEPcb
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L55
	call	GetCurrentProcess
	addl	$1121, %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob11GetFullPathEPcS1_
	movl	-4(%ebp), %eax
	movl	%eax, -8(%ebp)
	jmp	.L54
.L55:
	movl	$0, -8(%ebp)
.L54:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob15ChangeDirectoryEPc, .-_ZN6Kernel2Ob15ChangeDirectoryEPc
	.align 2
.globl _ZN6Kernel6Object7GetNameEPc
	.type	_ZN6Kernel6Object7GetNameEPc, @function
_ZN6Kernel6Object7GetNameEPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	addl	$32, %eax
	movl	%eax, 4(%esp)
	movl	12(%ebp), %eax
	movl	%eax, (%esp)
	call	CopyString
	leave
	ret
	.size	_ZN6Kernel6Object7GetNameEPc, .-_ZN6Kernel6Object7GetNameEPc
	.align 2
.globl _ZN6Kernel6Object6CreateEv
	.type	_ZN6Kernel6Object6CreateEv, @function
_ZN6Kernel6Object6CreateEv:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$296, %esp
	cmpl	$0, obNextId
	jne	.L59
	movl	$.LC0, 4(%esp)
	movl	8(%ebp), %eax
	addl	$32, %eax
	movl	%eax, (%esp)
	call	CompareString
	testb	%al, %al
	je	.L59
	movl	$.LC0, 4(%esp)
	movl	8(%ebp), %eax
	addl	$32, %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	8(%ebp), %edx
	movl	obNextId, %eax
	incl	obNextId
	movl	%eax, 28(%edx)
	movl	$1, -272(%ebp)
	jmp	.L58
.L59:
	movl	$0, 8(%esp)
	leal	-264(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	addl	$32, %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob9ParsePathEPcS1_b
	movl	%eax, -268(%ebp)
	cmpl	$0, -268(%ebp)
	je	.L60
	movl	-268(%ebp), %eax
	movl	%eax, 4(%esp)
	leal	-264(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob6SearchEPcPNS_6ObjectE
	testl	%eax, %eax
	jne	.L60
	movl	8(%ebp), %eax
	addl	$4, %eax
	movl	%eax, 4(%esp)
	movl	-268(%ebp), %eax
	addl	$4, %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel4Tree8AddChildEPS0_
	leal	-264(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	addl	$32, %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	8(%ebp), %edx
	movl	obNextId, %eax
	incl	obNextId
	movl	%eax, 28(%edx)
	movl	$1, -272(%ebp)
	jmp	.L58
.L60:
	movl	$1, -272(%ebp)
.L58:
	movl	-272(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel6Object6CreateEv, .-_ZN6Kernel6Object6CreateEv
	.align 2
.globl _ZN6Kernel6Object7SetNameEPc
	.type	_ZN6Kernel6Object7SetNameEPc, @function
_ZN6Kernel6Object7SetNameEPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	addl	$32, %eax
	movl	%eax, (%esp)
	call	CopyString
	movl	$1, %eax
	leave
	ret
	.size	_ZN6Kernel6Object7SetNameEPc, .-_ZN6Kernel6Object7SetNameEPc
	.align 2
.globl _ZN6Kernel6Object5GetIDEv
	.type	_ZN6Kernel6Object5GetIDEv, @function
_ZN6Kernel6Object5GetIDEv:
	pushl	%ebp
	movl	%esp, %ebp
	movl	8(%ebp), %eax
	movl	28(%eax), %eax
	leave
	ret
	.size	_ZN6Kernel6Object5GetIDEv, .-_ZN6Kernel6Object5GetIDEv
	.align 2
.globl _ZN6Kernel2Ob6DeleteEPc
	.type	_ZN6Kernel2Ob6DeleteEPc, @function
_ZN6Kernel2Ob6DeleteEPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	$0, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob4OpenEPcb
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	jne	.L66
	movl	$4, -12(%ebp)
	jmp	.L65
.L66:
	movl	-4(%ebp), %eax
	addl	$4, %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel4Tree8GetChildEv
	testl	%eax, %eax
	je	.L67
	movl	$3, -12(%ebp)
	jmp	.L65
.L67:
	movl	-4(%ebp), %eax
	movl	(%eax), %edx
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	movl	(%edx), %eax
	call	*%eax
	movl	%eax, -8(%ebp)
	cmpl	$1, -8(%ebp)
	jne	.L68
	movl	-4(%ebp), %eax
	movl	%eax, -16(%ebp)
	cmpl	$0, -16(%ebp)
	je	.L68
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6ObjectD1Ev
	movl	-16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZdlPv
.L68:
	movl	-8(%ebp), %eax
	movl	%eax, -12(%ebp)
.L65:
	movl	-12(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob6DeleteEPc, .-_ZN6Kernel2Ob6DeleteEPc
	.align 2
.globl _ZN6Kernel6Object4ReadEPhii
	.type	_ZN6Kernel6Object4ReadEPhii, @function
_ZN6Kernel6Object4ReadEPhii:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$40, %esp
	movl	8(%ebp), %eax
	cmpl	$0, 288(%eax)
	je	.L72
	movl	8(%ebp), %eax
	movl	288(%eax), %eax
	movl	(%eax), %edx
	addl	$4, %edx
	movl	20(%ebp), %eax
	movl	%eax, 20(%esp)
	movl	16(%ebp), %eax
	movl	%eax, 16(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 12(%esp)
	movl	$3, 8(%esp)
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	288(%eax), %eax
	movl	%eax, (%esp)
	movl	(%edx), %eax
	call	*%eax
	movl	$1, -4(%ebp)
	jmp	.L71
.L72:
	movl	$7, -4(%ebp)
.L71:
	movl	-4(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel6Object4ReadEPhii, .-_ZN6Kernel6Object4ReadEPhii
	.align 2
.globl _ZN6Kernel6Object5WriteEPc
	.type	_ZN6Kernel6Object5WriteEPc, @function
_ZN6Kernel6Object5WriteEPc:
	pushl	%ebp
	movl	%esp, %ebp
	movl	$7, %eax
	leave
	ret
	.size	_ZN6Kernel6Object5WriteEPc, .-_ZN6Kernel6Object5WriteEPc
	.align 2
.globl _ZN6Kernel6Object5CloseEv
	.type	_ZN6Kernel6Object5CloseEv, @function
_ZN6Kernel6Object5CloseEv:
	pushl	%ebp
	movl	%esp, %ebp
	movl	8(%ebp), %eax
	cmpl	$0, 292(%eax)
	je	.L75
	movl	8(%ebp), %eax
	decl	292(%eax)
.L75:
	movl	$1, %eax
	leave
	ret
	.size	_ZN6Kernel6Object5CloseEv, .-_ZN6Kernel6Object5CloseEv
	.align 2
.globl _ZN6Kernel2Ob12GetAttributeEjPcPv
	.type	_ZN6Kernel2Ob12GetAttributeEjPcPv, @function
_ZN6Kernel2Ob12GetAttributeEjPcPv:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L77
	movl	16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object12GetAttributeEPcPv
	movl	%eax, -8(%ebp)
	jmp	.L76
.L77:
	movl	$0, -8(%ebp)
.L76:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob12GetAttributeEjPcPv, .-_ZN6Kernel2Ob12GetAttributeEjPcPv
	.align 2
.globl _ZN6Kernel2Ob16GetAttributeSizeEjPc
	.type	_ZN6Kernel2Ob16GetAttributeSizeEjPc, @function
_ZN6Kernel2Ob16GetAttributeSizeEjPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L79
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object16GetAttributeSizeEPc
	movl	%eax, -8(%ebp)
	jmp	.L78
.L79:
	movl	$0, -8(%ebp)
.L78:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob16GetAttributeSizeEjPc, .-_ZN6Kernel2Ob16GetAttributeSizeEjPc
	.align 2
.globl _ZN6Kernel2Ob12SetAttributeEjPcPvNS_13AttributeTypeEj
	.type	_ZN6Kernel2Ob12SetAttributeEjPcPvNS_13AttributeTypeEj, @function
_ZN6Kernel2Ob12SetAttributeEjPcPvNS_13AttributeTypeEj:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L80
	movl	24(%ebp), %eax
	movl	%eax, 16(%esp)
	movl	20(%ebp), %eax
	movl	%eax, 12(%esp)
	movl	16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object12SetAttributeEPcPvNS_13AttributeTypeEj
.L80:
	leave
	ret
	.size	_ZN6Kernel2Ob12SetAttributeEjPcPvNS_13AttributeTypeEj, .-_ZN6Kernel2Ob12SetAttributeEjPcPvNS_13AttributeTypeEj
	.align 2
.globl _ZN6Kernel2Ob5WriteEjPc
	.type	_ZN6Kernel2Ob5WriteEjPc, @function
_ZN6Kernel2Ob5WriteEjPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L83
	movl	-4(%ebp), %eax
	movl	(%eax), %edx
	addl	$12, %edx
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	movl	(%edx), %eax
	call	*%eax
	movl	%eax, -8(%ebp)
	jmp	.L82
.L83:
	movl	$8, -8(%ebp)
.L82:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob5WriteEjPc, .-_ZN6Kernel2Ob5WriteEjPc
	.align 2
.globl _ZN6Kernel2Ob4ReadEjPhii
	.type	_ZN6Kernel2Ob4ReadEjPhii, @function
_ZN6Kernel2Ob4ReadEjPhii:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L85
	movl	-4(%ebp), %eax
	movl	(%eax), %edx
	addl	$8, %edx
	movl	20(%ebp), %eax
	movl	%eax, 12(%esp)
	movl	16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	movl	(%edx), %eax
	call	*%eax
	movl	%eax, -8(%ebp)
	jmp	.L84
.L85:
	movl	$8, -8(%ebp)
.L84:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob4ReadEjPhii, .-_ZN6Kernel2Ob4ReadEjPhii
	.align 2
.globl _ZN6Kernel2Ob7GetSizeEj
	.type	_ZN6Kernel2Ob7GetSizeEj, @function
_ZN6Kernel2Ob7GetSizeEj:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L87
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object7GetSizeEv
	movl	%eax, -8(%ebp)
	jmp	.L86
.L87:
	movl	$-2, -8(%ebp)
.L86:
	movl	-8(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob7GetSizeEj, .-_ZN6Kernel2Ob7GetSizeEj
	.align 2
.globl _ZN6Kernel2Ob10OpenHandleEPcPib
	.type	_ZN6Kernel2Ob10OpenHandleEPcPib, @function
_ZN6Kernel2Ob10OpenHandleEPcPib:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$36, %esp
	movl	16(%ebp), %eax
	movb	%al, -5(%ebp)
	movzbl	-5(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob4OpenEPcb
	movl	%eax, -12(%ebp)
	cmpl	$0, -12(%ebp)
	jne	.L89
	movl	$4, -20(%ebp)
	jmp	.L88
.L89:
	movl	$20, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	-12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel12ObjectHandleC1EPNS_6ObjectE
	movl	%ebx, -16(%ebp)
	call	GetCurrentProcess
	movl	568(%eax), %edx
	movl	-16(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%edx, (%esp)
	call	_ZN6Kernel10LinkedList7AddItemEPNS_8ListItemE
	movl	12(%ebp), %edx
	movl	-12(%ebp), %eax
	movl	300(%eax), %eax
	movl	%eax, (%edx)
	movl	-16(%ebp), %eax
	movl	16(%eax), %eax
	movl	%eax, -20(%ebp)
.L88:
	movl	-20(%ebp), %eax
	addl	$36, %esp
	popl	%ebx
	leave
	ret
	.size	_ZN6Kernel2Ob10OpenHandleEPcPib, .-_ZN6Kernel2Ob10OpenHandleEPcPib
	.align 2
.globl _ZN6Kernel2Ob19GetObjectFromHandleEj
	.type	_ZN6Kernel2Ob19GetObjectFromHandleEj, @function
_ZN6Kernel2Ob19GetObjectFromHandleEj:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	call	GetCurrentProcess
	movl	568(%eax), %eax
	movl	%eax, -8(%ebp)
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList5ResetEv
.L91:
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList11CurrentItemEv
	movl	%eax, -4(%ebp)
	testl	%eax, %eax
	jne	.L93
	jmp	.L92
.L93:
	movl	-4(%ebp), %eax
	movl	16(%eax), %eax
	cmpl	8(%ebp), %eax
	jne	.L94
	movl	-4(%ebp), %eax
	movl	12(%eax), %eax
	movl	%eax, -12(%ebp)
	jmp	.L90
.L94:
	movl	-8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel10LinkedList4NextEv
	jmp	.L91
.L92:
	movl	$0, -12(%ebp)
.L90:
	movl	-12(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel2Ob19GetObjectFromHandleEj, .-_ZN6Kernel2Ob19GetObjectFromHandleEj
	.align 2
.globl _ZN6Kernel2Ob5CloseEj
	.type	_ZN6Kernel2Ob5CloseEj, @function
_ZN6Kernel2Ob5CloseEj:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	cmpl	$0, -4(%ebp)
	je	.L95
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object5CloseEv
.L95:
	leave
	ret
	.size	_ZN6Kernel2Ob5CloseEj, .-_ZN6Kernel2Ob5CloseEj
	.align 2
.globl _ZN6Kernel2Ob6CreateEijjjj
	.type	_ZN6Kernel2Ob6CreateEijjjj, @function
_ZN6Kernel2Ob6CreateEijjjj:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%esi
	pushl	%ebx
	subl	$48, %esp
	movl	8(%ebp), %eax
	movl	%eax, -24(%ebp)
	cmpl	$4, -24(%ebp)
	je	.L102
	cmpl	$4, -24(%ebp)
	jg	.L106
	cmpl	$3, -24(%ebp)
	je	.L99
	jmp	.L104
.L106:
	cmpl	$5, -24(%ebp)
	je	.L103
	jmp	.L104
.L99:
	call	GetCurrentProcess
	movl	%eax, -16(%ebp)
	cmpl	$0, 16(%ebp)
	je	.L100
	movl	16(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -20(%ebp)
	testl	%eax, %eax
	je	.L100
	movl	-20(%ebp), %eax
	cmpl	$5, 300(%eax)
	jne	.L100
	movl	-20(%ebp), %eax
	movl	%eax, -16(%ebp)
.L100:
	movl	$20, (%esp)
	call	_Znwj
	movl	%eax, %esi
	movl	$348, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	24(%ebp), %eax
	movl	%eax, 16(%esp)
	cmpl	$0, 20(%ebp)
	setne	%al
	movzbl	%al, %eax
	movl	%eax, 12(%esp)
	movl	-16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel6ThreadC1EPFvvEPNS_7ProcessEbNS_2Ps14ThreadPriorityE
	movl	%ebx, %eax
	movl	%eax, 4(%esp)
	movl	%esi, (%esp)
	call	_ZN6Kernel12ObjectHandleC1EPNS_6ObjectE
	movl	%esi, -12(%ebp)
	jmp	.L98
.L102:
	movl	$20, (%esp)
	call	_Znwj
	movl	%eax, %esi
	movl	$312, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	cmpl	$0, 20(%ebp)
	setne	%al
	movzbl	%al, %eax
	movl	%eax, 12(%esp)
	movl	16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel5TimerC1EPcjb
	movl	%ebx, %eax
	movl	%eax, 4(%esp)
	movl	%esi, (%esp)
	call	_ZN6Kernel12ObjectHandleC1EPNS_6ObjectE
	movl	%esi, -12(%ebp)
	jmp	.L98
.L103:
	movl	$20, (%esp)
	call	_Znwj
	movl	%eax, %esi
	movl	$1380, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	24(%ebp), %eax
	movl	%eax, 16(%esp)
	cmpl	$0, 20(%ebp)
	setne	%al
	movzbl	%al, %eax
	movl	%eax, 12(%esp)
	movl	16(%ebp), %eax
	movl	%eax, 8(%esp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel7ProcessC1EPcS1_bNS_2Ps8PriorityE
	movl	%ebx, %eax
	movl	%eax, 4(%esp)
	movl	%esi, (%esp)
	call	_ZN6Kernel12ObjectHandleC1EPNS_6ObjectE
	movl	%esi, -12(%ebp)
	jmp	.L98
.L104:
	movl	$20, (%esp)
	call	_Znwj
	movl	%eax, %esi
	movl	$308, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN6Kernel6ObjectC1EPc
	movl	%ebx, 4(%esp)
	movl	%esi, (%esp)
	call	_ZN6Kernel12ObjectHandleC1EPNS_6ObjectE
	movl	%esi, -12(%ebp)
.L98:
	call	GetCurrentProcess
	movl	568(%eax), %edx
	movl	-12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%edx, (%esp)
	call	_ZN6Kernel10LinkedList7AddItemEPNS_8ListItemE
	movl	-12(%ebp), %eax
	movl	16(%eax), %eax
	addl	$48, %esp
	popl	%ebx
	popl	%esi
	leave
	ret
	.size	_ZN6Kernel2Ob6CreateEijjjj, .-_ZN6Kernel2Ob6CreateEijjjj
	.align 2
.globl _ZN6Kernel2Ob19GetCurrentDirectoryEPc
	.type	_ZN6Kernel2Ob19GetCurrentDirectoryEPc, @function
_ZN6Kernel2Ob19GetCurrentDirectoryEPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	call	GetCurrentProcess
	movl	%eax, %edx
	movl	8(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	%edx, (%esp)
	call	_ZN6Kernel7Process19GetWorkingDirectoryEPc
	leave
	ret
	.size	_ZN6Kernel2Ob19GetCurrentDirectoryEPc, .-_ZN6Kernel2Ob19GetCurrentDirectoryEPc
	.align 2
.globl _ZN6Kernel2Ob17GetNameFromHandleEjPc
	.type	_ZN6Kernel2Ob17GetNameFromHandleEjPc, @function
_ZN6Kernel2Ob17GetNameFromHandleEjPc:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$24, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel2Ob19GetObjectFromHandleEj
	movl	%eax, -4(%ebp)
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	-4(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel6Object7GetNameEPc
	leave
	ret
	.size	_ZN6Kernel2Ob17GetNameFromHandleEjPc, .-_ZN6Kernel2Ob17GetNameFromHandleEjPc
	.align 2
.globl _ZN6Kernel6Object6DeleteEv
	.type	_ZN6Kernel6Object6DeleteEv, @function
_ZN6Kernel6Object6DeleteEv:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$4, %esp
	movl	8(%ebp), %eax
	cmpl	$1, 292(%eax)
	jbe	.L110
	movl	$9, -4(%ebp)
	jmp	.L109
.L110:
	movl	$1, -4(%ebp)
.L109:
	movl	-4(%ebp), %eax
	leave
	ret
	.size	_ZN6Kernel6Object6DeleteEv, .-_ZN6Kernel6Object6DeleteEv
	.weak	_ZTVN6Kernel6ObjectE
	.section	.gnu.linkonce.r._ZTVN6Kernel6ObjectE,"a",@progbits
	.align 8
	.type	_ZTVN6Kernel6ObjectE, @object
	.size	_ZTVN6Kernel6ObjectE, 24
_ZTVN6Kernel6ObjectE:
	.long	0
	.long	0
	.long	_ZN6Kernel6Object6DeleteEv
	.long	_ZN6Kernel6Object5QueryEPvNS_9QueryTypeEPhii
	.long	_ZN6Kernel6Object4ReadEPhii
	.long	_ZN6Kernel6Object5WriteEPc
	.section	.gnu.linkonce.t._ZN6Kernel6ObjectD1Ev,"ax",@progbits
	.align 2
	.weak	_ZN6Kernel6ObjectD1Ev
	.type	_ZN6Kernel6ObjectD1Ev, @function
_ZN6Kernel6ObjectD1Ev:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	movl	$_ZTVN6Kernel6ObjectE+8, (%eax)
	movl	8(%ebp), %eax
	addl	$4, %eax
	movl	%eax, (%esp)
	call	_ZN6Kernel4TreeD2Ev
	leave
	ret
	.size	_ZN6Kernel6ObjectD1Ev, .-_ZN6Kernel6ObjectD1Ev
	.section	.note.GNU-stack,"",@progbits
	.ident	"GCC: (GNU) 3.3.5 (Debian 1:3.3.5-8ubuntu2)"
