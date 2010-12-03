	.file	"initfini.c"
/APP
	
#include "defs.h"
	
/*@HEADER_ENDS*/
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
	.ident	"GCC: (GNU) 4.5.1"
