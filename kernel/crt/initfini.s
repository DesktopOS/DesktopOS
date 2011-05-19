	.file	"initfini.c"
/APP
	
#include "defs.h"
	
/*@HEADER_ENDS*/
	
/*@TESTS_BEGIN*/
/NO_APP
	.text
.globl dummy
	.type	dummy, @function
dummy:
	pushl	%ebp
	movl	%esp, %ebp
	subl	$8, %esp
	movl	8(%ebp), %eax
	testl	%eax, %eax
	je	.L1
	call	*%eax
.L1:
	leave
	ret
	.size	dummy, .-dummy
/APP
	
/*@TESTS_END*/
	
/*@_init_PROLOG_BEGINS*/
	.section .init
/NO_APP
	.section	.init,"ax",@progbits
.globl _init
	.type	_init, @function
_init:
	pushl	%ebp
	movl	%esp, %ebp
/APP
/  85 "crt/initfini.c" 1
	ALIGN
/  0 "" 2
/  86 "crt/initfini.c" 1
	END_INIT
/  0 "" 2
/  88 "crt/initfini.c" 1
	
/*@_init_PROLOG_ENDS*/
/  0 "" 2
/  89 "crt/initfini.c" 1
	
/*@_init_EPILOG_BEGINS*/
/  0 "" 2
/  90 "crt/initfini.c" 1
	.section .init
/  0 "" 2
/NO_APP
	popl	%ebp
	ret
	.size	_init, .-_init
/APP
	END_INIT
	
/*@_init_EPILOG_ENDS*/
	
/*@_fini_PROLOG_BEGINS*/
	.section .fini
/NO_APP
	.section	.fini,"ax",@progbits
.globl _fini
	.type	_fini, @function
_fini:
	pushl	%ebp
	movl	%esp, %ebp
	pushl	%ebx
	subl	$4, %esp
	call	__i686.get_pc_thunk.bx
	addl	$_GLOBAL_OFFSET_TABLE_, %ebx
/APP
/  105 "crt/initfini.c" 1
	ALIGN
/  0 "" 2
/  106 "crt/initfini.c" 1
	END_FINI
/  0 "" 2
/  107 "crt/initfini.c" 1
	
/*@_fini_PROLOG_ENDS*/
/  0 "" 2
/NO_APP
	call	i_am_not_a_leaf@PLT
/APP
/  118 "crt/initfini.c" 1
	
/*@_fini_EPILOG_BEGINS*/
/  0 "" 2
/  119 "crt/initfini.c" 1
	.section .fini
/  0 "" 2
/NO_APP
	addl	$4, %esp
	popl	%ebx
	popl	%ebp
	ret
	.size	_fini, .-_fini
/APP
	END_FINI
	
/*@_fini_EPILOG_ENDS*/
	
/*@TRAILER_BEGINS*/
	.section	.text.__i686.get_pc_thunk.bx,"axG",@progbits,__i686.get_pc_thunk.bx,comdat
.globl __i686.get_pc_thunk.bx
	.hidden	__i686.get_pc_thunk.bx
	.type	__i686.get_pc_thunk.bx, @function
__i686.get_pc_thunk.bx:
	movl	(%esp), %ebx
	ret
/NO_APP
	.ident	"GCC: (GNU) 4.5.2"
