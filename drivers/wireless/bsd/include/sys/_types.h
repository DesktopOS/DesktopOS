/*
 * OpenBSD's base types, from the compiler's own definitions.
 */
#ifndef _SYS__TYPES_H_
#define _SYS__TYPES_H_

#include <sys/cdefs.h>

typedef __INT8_TYPE__ __int8_t;
typedef __UINT8_TYPE__ __uint8_t;
typedef __INT16_TYPE__ __int16_t;
typedef __UINT16_TYPE__ __uint16_t;
typedef __INT32_TYPE__ __int32_t;
typedef __UINT32_TYPE__ __uint32_t;
/* long long on every OpenBSD platform, which the sources' printf formats rely on. */
typedef long long __int64_t;
typedef unsigned long long __uint64_t;
typedef __INTPTR_TYPE__ __intptr_t;
typedef __UINTPTR_TYPE__ __uintptr_t;
typedef __SIZE_TYPE__ __size_t;
typedef __PTRDIFF_TYPE__ __ssize_t;
typedef __INTMAX_TYPE__ __intmax_t;
typedef __UINTMAX_TYPE__ __uintmax_t;
typedef long __register_t;
typedef unsigned long __vaddr_t;
typedef unsigned long __paddr_t;
typedef unsigned long __vsize_t;
typedef unsigned long __psize_t;
typedef __int64_t __time_t;
typedef int __clockid_t;
typedef __int64_t __off_t;
typedef __uint32_t __socklen_t;
typedef __uint8_t __sa_family_t;
typedef __uint32_t __in_addr_t;
typedef __uint16_t __in_port_t;
typedef int __pid_t;
typedef __uint32_t __uid_t;
typedef __uint32_t __gid_t;
typedef __uint32_t __mode_t;
typedef long __suseconds_t;
typedef __builtin_va_list __va_list;

#endif
