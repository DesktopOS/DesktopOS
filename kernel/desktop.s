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
.globl ch
	.data
	.align 4
	.type	ch, @object
	.size	ch, 4
ch:
	.long	7
.globl param
	.bss
	.align 4
	.type	param, @object
	.size	param, 4
param:
	.zero	4
.globl param
	.align 4
	.type	param, @object
	.size	param, 4
param:
	.zero	4
	.section	.ctors,"aw",@progbits
	.align 4
	.long	_GLOBAL__I_param
	.section	.note.GNU-stack,"",@progbits
	.ident	"GCC: (GNU) 3.3.4 (Debian 1:3.3.4-9ubuntu5)"
