/*
 * The parts of OpenBSD's <sys/types.h> the vendored kernel sources use.
 */
#ifndef _SYS_TYPES_H_
#define _SYS_TYPES_H_

#include <machine/endian.h>
#include <stddef.h>
#include <sys/_types.h>

typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef unsigned char unchar;
typedef unsigned short ushort;
typedef unsigned int uint;
typedef unsigned long ulong;

typedef __int8_t int8_t;
typedef __uint8_t uint8_t;
typedef __int16_t int16_t;
typedef __uint16_t uint16_t;
typedef __int32_t int32_t;
typedef __uint32_t uint32_t;
typedef __int64_t int64_t;
typedef __uint64_t uint64_t;
typedef __intptr_t intptr_t;
typedef __uintptr_t uintptr_t;
typedef __intmax_t intmax_t;
typedef __uintmax_t uintmax_t;

typedef __uint8_t u_int8_t;
typedef __uint16_t u_int16_t;
typedef __uint32_t u_int32_t;
typedef __uint64_t u_int64_t;

typedef __int64_t quad_t;
typedef __uint64_t u_quad_t;

typedef char *caddr_t;
typedef __size_t size_t;
typedef __ssize_t ssize_t;
typedef __time_t time_t;
typedef __clockid_t clockid_t;
typedef __off_t off_t;
typedef __socklen_t socklen_t;
typedef __sa_family_t sa_family_t;
typedef __in_addr_t in_addr_t;
typedef __in_port_t in_port_t;
typedef __pid_t pid_t;
typedef __uid_t uid_t;
typedef __gid_t gid_t;
typedef __mode_t mode_t;
typedef __suseconds_t suseconds_t;
typedef __register_t register_t;
typedef __vaddr_t vaddr_t;
typedef __paddr_t paddr_t;
typedef __vsize_t vsize_t;
typedef __psize_t psize_t;
typedef __uint64_t bus_addr_t;
typedef __uint64_t bus_size_t;

#ifndef __cplusplus
typedef _Bool bool;
#define true 1
#define false 0
#endif

#define NBBY 8

#include <sys/endian.h>

#endif
