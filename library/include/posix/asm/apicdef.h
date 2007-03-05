/* All asm/ files are generated and point to the corresponding
 * file in asm-i386 or asm-x86_64. To regenerate, run "generate-asm"
 */

#ifndef __i386STUB__APICDEF_H__
#define __i386STUB__APICDEF_H__

#ifdef __x86_64__
#include <asm-x86_64/apicdef.h>
#else
#include <asm-i386/apicdef.h>
#endif

#endif /* !__i386STUB__APICDEF_H__ */
