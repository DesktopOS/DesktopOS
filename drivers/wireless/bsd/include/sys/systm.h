/*
 * The parts of OpenBSD's <sys/systm.h> the vendored kernel sources use. Functions whose names a C
 * library also defines are renamed, so the layer never calls one by accident with other semantics.
 */
#ifndef _SYS_SYSTM_H_
#define _SYS_SYSTM_H_

#include <sys/queue.h>
#include <sys/stdarg.h>
#include <sys/time.h>
#include <sys/types.h>

struct proc;
extern struct proc *bsd_curproc;
#define curproc bsd_curproc

extern int hz;
extern volatile unsigned long jiffies;
#define ticks ((int)bsd_ticks())
int bsd_ticks(void);

/* String and memory functions: the compiler's, with the C library's symbols behind them. */
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strchr(const char *, int);
int snprintf(char *, size_t, const char *, ...) __attribute__((__format__(__printf__, 3, 4)));
int vsnprintf(char *, size_t, const char *, __builtin_va_list);
#define bcopy(s, d, n) __builtin_memmove((d), (s), (n))
#define bzero(b, n) __builtin_memset((b), 0, (n))
#define bcmp(a, b, n) __builtin_memcmp((a), (b), (n))

size_t bsd_strlcpy(char *, const char *, size_t);
size_t bsd_strlcat(char *, const char *, size_t);
size_t bsd_strnlen(const char *, size_t);
void bsd_explicit_bzero(void *, size_t);
int bsd_timingsafe_bcmp(const void *, const void *, size_t);
#define strlcpy bsd_strlcpy
#define strlcat bsd_strlcat
#define strnlen bsd_strnlen
#define explicit_bzero bsd_explicit_bzero
#define timingsafe_bcmp bsd_timingsafe_bcmp

int bsd_printf(const char *, ...) __attribute__((__format__(__printf__, 1, 2)));
int bsd_vprintf(const char *, __builtin_va_list);
/* As printf, but logged at the debug level: a driver's own debugging messages, not OpenBSD's. */
int bsd_debugf(const char *, ...) __attribute__((__format__(__printf__, 1, 2)));
__dead void bsd_panic(const char *, ...) __attribute__((__format__(__printf__, 1, 2)));
#define printf bsd_printf
#define vprintf bsd_vprintf
#define panic bsd_panic
#define addlog bsd_printf

void bsd_assert_failed(const char *, const char *, int, const char *);
#define KASSERT(e) ((e) ? (void)0 : bsd_assert_failed(__FILE__, __func__, __LINE__, #e))
#define KASSERTMSG(e, msg, ...) KASSERT(e)
#define KDASSERT(e) ((void)0)
#define CTASSERT(x) _Static_assert(x, #x)

uint32_t bsd_arc4random(void);
uint32_t bsd_arc4random_uniform(uint32_t);
void bsd_arc4random_buf(void *, size_t);
#define arc4random bsd_arc4random
#define arc4random_uniform bsd_arc4random_uniform
#define arc4random_buf bsd_arc4random_buf

/* There is no copy between address spaces: callers pass pointers in this program. */
int copyin(const void *, void *, size_t);
int copyout(const void *, void *, size_t);
int copyinstr(const void *, void *, size_t, size_t *);
int suser(struct proc *);

/* Sleep queues. The interlocked variants have nothing to release beyond the kernel lock. */
struct mutex;
struct rwlock;
int tsleep(const volatile void *, int, const char *, int);
int tsleep_nsec(const volatile void *, int, const char *, uint64_t);
int msleep_nsec(const volatile void *, struct mutex *, int, const char *, uint64_t);
int rwsleep_nsec(const volatile void *, struct rwlock *, int, const char *, uint64_t);
void wakeup(const volatile void *);
void wakeup_n(const volatile void *, int);
void wakeup_one(const volatile void *);
#define sleep_setup(...) bsd_unsupported_sleep_setup()

void DELAY(int);
#define delay(us) DELAY(us)

/* The kernel lock, which is the host lock. Interrupt priority levels mean nothing beside it. */
void bsd_kernel_lock(void);
void bsd_kernel_unlock(void);
int bsd_kernel_locked(void);
#define KERNEL_LOCK() bsd_kernel_lock()
#define KERNEL_UNLOCK() bsd_kernel_unlock()
#define KERNEL_ASSERT_LOCKED() KASSERT(bsd_kernel_locked())
#define KERNEL_ASSERT_UNLOCKED() ((void)0)
#define NET_LOCK() ((void)0)
#define NET_UNLOCK() ((void)0)
#define NET_LOCK_SHARED() ((void)0)
#define NET_UNLOCK_SHARED() ((void)0)
#define NET_ASSERT_LOCKED() ((void)0)
#define NET_ASSERT_UNLOCKED() ((void)0)
#define NET_ASSERT_LOCKED_EXCLUSIVE() ((void)0)

#define IPL_NONE 0
#define IPL_SOFTNET 1
#define IPL_NET 2
#define IPL_HIGH 3
#define IPL_MPSAFE 0x100
#define IPL_MPFLOOR IPL_NET
static inline int splnet(void) { return 0; }
static inline int splsoftnet(void) { return 0; }
static inline int splhigh(void) { return 0; }
static inline int splvm(void) { return 0; }
static inline void splx(int s) { (void)s; }
#define splassert(x) ((void)0)
#define splsoftassert(x) ((void)0)

#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))

static inline int abs(int a) { return a < 0 ? -a : a; }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline unsigned int min(unsigned int a, unsigned int b) { return a < b ? a : b; }
static inline unsigned int max(unsigned int a, unsigned int b) { return a > b ? a : b; }
static inline long lmin(long a, long b) { return a < b ? a : b; }
static inline unsigned long ulmin(unsigned long a, unsigned long b) { return a < b ? a : b; }

/* The last set bit, counting from 1, or 0 for none, as libkern's fls and flsl. */
static inline int fls(int mask) { return mask ? 32 - __builtin_clz((unsigned int)mask) : 0; }
static inline int flsl(long mask) {
  return mask ? (int)(8 * sizeof(long)) - __builtin_clzl((unsigned long)mask) : 0;
}

#endif
