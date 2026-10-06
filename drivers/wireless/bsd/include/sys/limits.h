#ifndef _SYS_LIMITS_H_
#define _SYS_LIMITS_H_
#define CHAR_BIT 8
#define INT_MAX __INT_MAX__
#define INT_MIN (-__INT_MAX__ - 1)
#define UINT_MAX (__INT_MAX__ * 2U + 1U)
#define LONG_MAX __LONG_MAX__
#define LONG_MIN (-__LONG_MAX__ - 1L)
#define ULONG_MAX (__LONG_MAX__ * 2UL + 1UL)
#define SHRT_MAX __SHRT_MAX__
#define USHRT_MAX (__SHRT_MAX__ * 2 + 1)
#define UCHAR_MAX 255
#define SSIZE_MAX __LONG_MAX__
#define SIZE_MAX __SIZE_MAX__
#endif
