/*
 * Byte order, from the compiler. Both targets and the build machine are little-endian.
 */
#ifndef _MACHINE_ENDIAN_H_
#define _MACHINE_ENDIAN_H_

#define _LITTLE_ENDIAN 1234
#define _BIG_ENDIAN 4321
#define _PDP_ENDIAN 3412
#define _BYTE_ORDER _LITTLE_ENDIAN
#define LITTLE_ENDIAN _LITTLE_ENDIAN
#define BIG_ENDIAN _BIG_ENDIAN
#define PDP_ENDIAN _PDP_ENDIAN
#define BYTE_ORDER _BYTE_ORDER

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The OpenBSD compatibility layer assumes a little-endian machine."
#endif

#endif
