	.file	"scheduler.cpp"
.globl tasks
	.bss
	.align 32
	.type	tasks, @object
	.size	tasks, 9728
tasks:
	.zero	9728
.globl nextTask
	.align 4
	.type	nextTask, @object
	.size	nextTask, 4
nextTask:
	.zero	4
.globl numTasks
	.align 4
	.type	numTasks, @object
	.size	numTasks, 4
numTasks:
	.zero	4
.globl psNextId
	.align 4
	.type	psNextId, @object
	.size	psNextId, 4
psNextId:
	.zero	4
	.text
	.align 2
.globl _ZN6Kernel7Process11RunNextTaskEv
	.type	_ZN6Kernel7Process11RunNextTaskEv, @function
_ZN6Kernel7Process11RunNextTaskEv:
.LFB3:
	pushl	%ebp
.LCFI0:
	movl	%esp, %ebp
.LCFI1:
	subl	$4, %esp
.LCFI2:
	movl	nextTask, %eax
	cmpl	numTasks, %eax
	jl	.L2
	movl	$0, nextTask
.L2:
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	tasks+8(%eax), %ecx
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	tasks+12(%eax), %eax
#APP
	mov %ecx, %ebpmov %eax, %esppopadiret
#NO_APP
	leave
	ret
.LFE3:
	.size	_ZN6Kernel7Process11RunNextTaskEv, .-_ZN6Kernel7Process11RunNextTaskEv
	.align 2
.globl _ZN6Kernel7Process19InitializeSchedulerEv
	.type	_ZN6Kernel7Process19InitializeSchedulerEv, @function
_ZN6Kernel7Process19InitializeSchedulerEv:
.LFB5:
	pushl	%ebp
.LCFI3:
	movl	%esp, %ebp
.LCFI4:
	movl	$0, psNextId
	movl	$0, numTasks
	movl	$0, nextTask
	popl	%ebp
	ret
.LFE5:
	.size	_ZN6Kernel7Process19InitializeSchedulerEv, .-_ZN6Kernel7Process19InitializeSchedulerEv
	.align 2
.globl _ZN6Kernel7Process7AddTaskEPFvvE
	.type	_ZN6Kernel7Process7AddTaskEPFvvE, @function
_ZN6Kernel7Process7AddTaskEPFvvE:
.LFB7:
	pushl	%ebp
.LCFI5:
	movl	%esp, %ebp
.LCFI6:
	pushl	%ebx
.LCFI7:
	subl	$4, %esp
.LCFI8:
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	movl	%eax, %ebx
	sall	$4, %ebx
	call	_ZN6Kernel14MmAllocatePageEv
	movl	%eax, tasks+8(%ebx)
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	movl	%eax, %ecx
	sall	$4, %ecx
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	tasks+8(%eax), %eax
	movl	%eax, tasks+12(%ecx)
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	movl	%eax, %edx
	sall	$4, %edx
	movl	8(%ebp), %eax
	movl	%eax, tasks+32(%edx)
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	$512, tasks+36(%eax)
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	movl	%eax, %edx
	sall	$4, %edx
	movl	psNextId, %eax
	incl	psNextId
	movl	%eax, tasks+40(%edx)
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	tasks+8(%eax), %eax
	movl	%eax, -8(%ebp)
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	tasks+8(%eax), %ecx
	movl	nextTask, %edx
	movl	%edx, %eax
	sall	$3, %eax
	addl	%edx, %eax
	addl	%eax, %eax
	addl	%edx, %eax
	sall	$4, %eax
	movl	tasks+32(%eax), %edx
#APP
	mov %esp, %eaxmov %ebp, %ebxmov %ecx, %espmov %esp, %ebppush %edxpush %cspushadmov %eax, %espmov %ebx, %ebp
#NO_APP
	incl	numTasks
	incl	nextTask
	addl	$4, %esp
	popl	%ebx
	popl	%ebp
	ret
.LFE7:
	.size	_ZN6Kernel7Process7AddTaskEPFvvE, .-_ZN6Kernel7Process7AddTaskEPFvvE
	.section	.eh_frame,"a",@progbits
.Lframe1:
	.long	.LECIE1-.LSCIE1
.LSCIE1:
	.long	0x0
	.byte	0x1
	.string	"zP"
	.uleb128 0x1
	.sleb128 -4
	.byte	0x8
	.uleb128 0x5
	.byte	0x0
	.long	__gxx_personality_v0
	.byte	0xc
	.uleb128 0x4
	.uleb128 0x4
	.byte	0x88
	.uleb128 0x1
	.align 4
.LECIE1:
.LSFDE5:
	.long	.LEFDE5-.LASFDE5
.LASFDE5:
	.long	.LASFDE5-.Lframe1
	.long	.LFB7
	.long	.LFE7-.LFB7
	.uleb128 0x0
	.byte	0x4
	.long	.LCFI5-.LFB7
	.byte	0xe
	.uleb128 0x8
	.byte	0x85
	.uleb128 0x2
	.byte	0x4
	.long	.LCFI6-.LCFI5
	.byte	0xd
	.uleb128 0x5
	.byte	0x4
	.long	.LCFI8-.LCFI6
	.byte	0x83
	.uleb128 0x3
	.align 4
.LEFDE5:
	.section	.note.GNU-stack,"",@progbits
	.ident	"GCC: (GNU) 3.3.4 (Debian 1:3.3.4-9ubuntu5)"
