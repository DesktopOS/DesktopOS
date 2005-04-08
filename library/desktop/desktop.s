	.file	"desktop.cpp"
.globl param
	.bss
	.align 32
	.type	param, @object
	.size	param, 32
param:
	.zero	32
.globl retn
	.align 4
	.type	retn, @object
	.size	retn, 4
retn:
	.zero	4
	.text
	.align 2
.globl _ZN7Desktop4OpenEPc
	.type	_ZN7Desktop4OpenEPc, @function
_ZN7Desktop4OpenEPc:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$20, %esp
	movl	8(%ebp), %eax
	movl	%eax, param
	leal	-8(%ebp), %eax
	movl	%eax, param+4
	movl	$0, %ecx
	movl	$param, %edx
#APP
	mov %ecx, %eax; mov %edx, %ebx; int $80; mov %eax, %edx
#NO_APP
	movl	%edx, retn
	movl	-8(%ebp), %eax
	cmpl	$1, %eax
	je	.L3
	jmp	.L4
.L3:
	movl	$4, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	retn, %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN7Desktop7ConsoleC1Ej
	movl	%ebx, %eax
	movl	%eax, -12(%ebp)
	movl	-12(%ebp), %eax
	movl	%eax, -16(%ebp)
	jmp	.L1
.L4:
	movl	$4, (%esp)
	call	_Znwj
	movl	%eax, %ebx
	movl	retn, %eax
	movl	%eax, 4(%esp)
	movl	%ebx, (%esp)
	call	_ZN7Desktop6ObjectC1Ej
	movl	%ebx, -12(%ebp)
	movl	-12(%ebp), %eax
	movl	%eax, -16(%ebp)
.L1:
	movl	-16(%ebp), %eax
	addl	$20, %esp
	popl	%ebx
	popl	%ebp
	ret
	.size	_ZN7Desktop4OpenEPc, .-_ZN7Desktop4OpenEPc
	.align 2
.globl _ZN7Desktop6ObjectC2Ej
	.type	_ZN7Desktop6ObjectC2Ej, @function
_ZN7Desktop6ObjectC2Ej:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$4, %esp
	cmpl	$8192, 12(%ebp)
	jne	.L7
	movl	$155611525, -4(%ebp)
	movl	-4(%ebp), %eax
	movb	$7, (%eax)
.L7:
	movl	8(%ebp), %edx
	movl	12(%ebp), %eax
	movl	%eax, (%edx)
	leave
	ret
	.size	_ZN7Desktop6ObjectC2Ej, .-_ZN7Desktop6ObjectC2Ej
	.align 2
.globl _ZN7Desktop6ObjectC1Ej
	.type	_ZN7Desktop6ObjectC1Ej, @function
_ZN7Desktop6ObjectC1Ej:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$4, %esp
	cmpl	$8192, 12(%ebp)
	jne	.L9
	movl	$155611525, -4(%ebp)
	movl	-4(%ebp), %eax
	movb	$7, (%eax)
.L9:
	movl	8(%ebp), %edx
	movl	12(%ebp), %eax
	movl	%eax, (%edx)
	leave
	ret
	.size	_ZN7Desktop6ObjectC1Ej, .-_ZN7Desktop6ObjectC1Ej
	.align 2
.globl _ZN7Desktop7ConsoleC2Ej
	.type	_ZN7Desktop7ConsoleC2Ej, @function
_ZN7Desktop7ConsoleC2Ej:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN7Desktop6ObjectC2Ej
	leave
	ret
	.size	_ZN7Desktop7ConsoleC2Ej, .-_ZN7Desktop7ConsoleC2Ej
	.align 2
.globl _ZN7Desktop7ConsoleC1Ej
	.type	_ZN7Desktop7ConsoleC1Ej, @function
_ZN7Desktop7ConsoleC1Ej:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	12(%ebp), %eax
	movl	%eax, 4(%esp)
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	_ZN7Desktop6ObjectC2Ej
	leave
	ret
	.size	_ZN7Desktop7ConsoleC1Ej, .-_ZN7Desktop7ConsoleC1Ej
	.align 2
.globl _ZN7Desktop19AllocateVirtualPageEiNS_6AccessE
	.type	_ZN7Desktop19AllocateVirtualPageEiNS_6AccessE, @function
_ZN7Desktop19AllocateVirtualPageEiNS_6AccessE:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	movl	8(%ebp), %eax
	movl	%eax, param
	movl	12(%ebp), %eax
	movl	%eax, param+4
	movl	$1, %ecx
	movl	$param, %edx
#APP
	mov %ecx, %eax; mov %edx, %ebx; int $80; mov %eax, %edx
#NO_APP
	movl	%edx, retn
	movl	retn, %eax
	popl	%ebx
	popl	%ebp
	ret
	.size	_ZN7Desktop19AllocateVirtualPageEiNS_6AccessE, .-_ZN7Desktop19AllocateVirtualPageEiNS_6AccessE
	.align 2
.globl _Znwj
	.type	_Znwj, @function
_Znwj:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	movl	%eax, (%esp)
	call	malloc
	leave
	ret
	.size	_Znwj, .-_Znwj
	.align 2
.globl _ZN7Desktop7Console9WriteLineEPc
	.type	_ZN7Desktop7Console9WriteLineEPc, @function
_ZN7Desktop7Console9WriteLineEPc:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	movl	8(%ebp), %eax
	movl	(%eax), %eax
	movl	%eax, param
	movl	12(%ebp), %eax
	movl	%eax, param+4
	movl	$2, %ecx
	movl	$param, %edx
#APP
	mov %ecx, %eax; mov %edx, %ebx; int $80; mov %eax, %edx
#NO_APP
	movl	%edx, retn
	popl	%ebx
	popl	%ebp
	ret
	.size	_ZN7Desktop7Console9WriteLineEPc, .-_ZN7Desktop7Console9WriteLineEPc
	.section	.note.GNU-stack,"",@progbits
	.ident	"GCC: (GNU) 3.3.4 (Debian 1:3.3.4-9ubuntu5)"
