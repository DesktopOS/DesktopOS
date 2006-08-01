/* All asm/ files are generated and point to the corresponding
 * file in asm-i386 or asm-x86_64. To regenerate, run "generate-asm"
 */

#ifndef __i386STUB__TERMBITS_H__
#define __i386STUB__TERMBITS_H__

#ifdef __x86_64__
#include <asm-x86_64/termbits.h>
#else
#include <asm-i386/termbits.h>
#endif

#endif /* !__i386STUB__TERMBITS_H__ */
