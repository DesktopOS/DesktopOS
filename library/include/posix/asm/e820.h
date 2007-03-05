/* All asm/ files are generated and point to the corresponding
 * file in asm-i386 or asm-x86_64. To regenerate, run "generate-asm"
 */

#ifndef __i386STUB__E820_H__
#define __i386STUB__E820_H__

#ifdef __x86_64__
#include <asm-x86_64/e820.h>
#else
#include <asm-i386/e820.h>
#endif

#endif /* !__i386STUB__E820_H__ */
