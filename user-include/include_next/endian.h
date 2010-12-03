#ifndef __MACHINE_ENDIAN_H__

#include <sys/config.h>
//CHANGED: added underscores in front of all defines
#ifndef __BIG_ENDIAN
#define __BIG_ENDIAN 4321
#endif
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif

#ifndef __BYTE_ORDER
#ifdef __IEEE_LITTLE_ENDIAN
#define __BYTE_ORDER __LITTLE_ENDIAN
#else
#define __BYTE_ORDER __BIG_ENDIAN
#endif
#endif

#endif /* __MACHINE_ENDIAN_H__ */
