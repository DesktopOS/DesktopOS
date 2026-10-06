/*
 * timeout(9). Handlers run on the layer's timer thread holding the kernel lock, as OpenBSD runs
 * them from the softclock interrupt.
 */
#ifndef _SYS_TIMEOUT_H_
#define _SYS_TIMEOUT_H_

#include <sys/queue.h>
#include <sys/time.h>

struct timeout {
  TAILQ_ENTRY(timeout) to_list;
  void (*to_func)(void *);
  void *to_arg;
  uint64_t to_deadline;
  int to_flags;
  int to_kclock;
};

#define TIMEOUT_PROC 0x01
#define TIMEOUT_ONQUEUE 0x02
#define TIMEOUT_INITIALIZED 0x04
#define TIMEOUT_TRIGGERED 0x08
#define TIMEOUT_MPSAFE 0x10

#define KCLOCK_NONE (-1)
#define KCLOCK_UPTIME 0

#define TIMEOUT_INITIALIZER_FLAGS(fn, arg, kclock, flags)                                          \
  {.to_func = (fn),                                                                                \
   .to_arg = (arg),                                                                                \
   .to_flags = (flags) | TIMEOUT_INITIALIZED,                                                      \
   .to_kclock = (kclock)}
#define TIMEOUT_INITIALIZER(fn, arg) TIMEOUT_INITIALIZER_FLAGS(fn, arg, KCLOCK_NONE, 0)

#define timeout_pending(to) ((to)->to_flags & TIMEOUT_ONQUEUE)
#define timeout_initialized(to) ((to)->to_flags & TIMEOUT_INITIALIZED)
#define timeout_triggered(to) ((to)->to_flags & TIMEOUT_TRIGGERED)

void timeout_set(struct timeout *, void (*)(void *), void *);
void timeout_set_flags(struct timeout *, void (*)(void *), void *, int, int);
void timeout_set_proc(struct timeout *, void (*)(void *), void *);
int timeout_add(struct timeout *, int);
int timeout_add_tv(struct timeout *, const struct timeval *);
int timeout_add_sec(struct timeout *, int);
int timeout_add_msec(struct timeout *, uint64_t);
int timeout_add_usec(struct timeout *, uint64_t);
int timeout_add_nsec(struct timeout *, uint64_t);
int timeout_abs_ts(struct timeout *, const struct timespec *);
int timeout_del(struct timeout *);
int timeout_del_barrier(struct timeout *);
void timeout_barrier(struct timeout *);

#endif
