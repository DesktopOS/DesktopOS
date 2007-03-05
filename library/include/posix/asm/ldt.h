/* All asm/ files are generated and point to the corresponding
 * file in asm-i386 or asm-x86_64. To regenerate, run "generate-asm"
 */

#ifndef __i386STUB__LDT_H__
#define __i386STUB__LDT_H__

#ifdef __x86_64__
#include <asm-x86_64/ldt.h>
#else
#include <asm-i386/ldt.h>
#endif

#endif /* !__i386STUB__LDT_H__ */
