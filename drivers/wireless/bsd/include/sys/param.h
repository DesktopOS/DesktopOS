/*
 * The parts of OpenBSD's <sys/param.h> the vendored kernel sources use.
 */
#ifndef _SYS_PARAM_H_
#define _SYS_PARAM_H_

#include <sys/errno.h>
#include <sys/limits.h>
#include <sys/syslimits.h>
#include <sys/time.h>
#include <sys/types.h>

#define CACHELINESIZE 64

#define MAXCOMLEN 24
#define MAXHOSTNAMELEN 256
#define MAXPATHLEN 1024
#define NODEV ((dev_t) - 1)

#define PAGE_SHIFT 12
#define PAGE_SIZE (1 << PAGE_SHIFT)
#define PAGE_MASK (PAGE_SIZE - 1)

#define MSIZE 256
#define MCLSHIFT 11
#define MCLBYTES (1 << MCLSHIFT)
#define MAXMCLBYTES (64 * 1024)
#define ALIGNBYTES (sizeof(long) - 1)
#define ALIGN(p) (((unsigned long)(p) + ALIGNBYTES) & ~ALIGNBYTES)
#define ALIGNED_POINTER(p, t) 1

#define PZERO 22
#define PSOCK 24
#define PWAIT 32
#define PLOCK 36
#define PPAUSE 40
#define PRIMASK 0x0ff
#define PCATCH 0x100
#define PNORELOCK 0x200

#define setbit(a, i) ((a)[(i) / NBBY] |= 1 << ((i) % NBBY))
#define clrbit(a, i) ((a)[(i) / NBBY] &= ~(1 << ((i) % NBBY)))
#define isset(a, i) ((a)[(i) / NBBY] & (1 << ((i) % NBBY)))
#define isclr(a, i) (((a)[(i) / NBBY] & (1 << ((i) % NBBY))) == 0)

#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define rounddown(x, y) (((x) / (y)) * (y))
#define powerof2(x) ((((x) - 1) & (x)) == 0)
#define nitems(_a) (sizeof((_a)) / sizeof((_a)[0]))
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))

#define SET(t, f) ((t) |= (f))
#define CLR(t, f) ((t) &= ~(f))
#define ISSET(t, f) ((t) & (f))

typedef int dev_t;

#endif
