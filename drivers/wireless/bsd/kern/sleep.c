/*
 * Sleep queues, reader-writer locks and reference counts. Each waits on the host's sleep queues,
 * which give up the kernel lock while waiting, as OpenBSD's do.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mutex.h>
#include <sys/refcnt.h>
#include <sys/rwlock.h>

#include "host.h"

void bsd_kernel_lock(void) { bsd_host_lock(); }
void bsd_kernel_unlock(void) { bsd_host_unlock(); }
int bsd_kernel_locked(void) { return bsd_host_locked(); }

int tsleep_nsec(const volatile void *channel, int priority, const char *message,
                uint64_t nanoseconds) {
  (void)priority;
  (void)message;
  KERNEL_ASSERT_LOCKED();
  if (nanoseconds == INFSLP) {
    bsd_host_sleep(channel, 0);
    return 0;
  }
  return bsd_host_sleep(channel, nanoseconds == 0 ? 1 : nanoseconds) ? EWOULDBLOCK : 0;
}

int tsleep(const volatile void *channel, int priority, const char *message, int ticks_) {
  if (ticks_ <= 0) {
    return tsleep_nsec(channel, priority, message, INFSLP);
  }
  return tsleep_nsec(channel, priority, message, (uint64_t)ticks_ * (1000000000ULL / hz));
}

int msleep_nsec(const volatile void *channel, struct mutex *mtx, int priority, const char *message,
                uint64_t nanoseconds) {
  mtx_leave(mtx);
  int error = tsleep_nsec(channel, priority, message, nanoseconds);
  if (!(priority & PNORELOCK)) {
    mtx_enter(mtx);
  }
  return error;
}

int rwsleep_nsec(const volatile void *channel, struct rwlock *rwl, int priority,
                 const char *message, uint64_t nanoseconds) {
  int writer = rw_status(rwl) == RW_WRITE;
  rw_exit(rwl);
  int error = tsleep_nsec(channel, priority, message, nanoseconds);
  if (!(priority & PNORELOCK)) {
    rw_enter(rwl, writer ? RW_WRITE : RW_READ);
  }
  return error;
}

void wakeup(const volatile void *channel) { bsd_host_wakeup(channel, 0); }
void wakeup_one(const volatile void *channel) { bsd_host_wakeup(channel, 1); }

void wakeup_n(const volatile void *channel, int count) {
  while (count-- > 0) {
    bsd_host_wakeup(channel, 1);
  }
}

/*
 * A writer is recorded only as present: OpenBSD's code never asks which thread holds a lock, only
 * whether it is held.
 */
#define RW_HELD_BY_WRITER ((void *)1)

void rw_init(struct rwlock *rwl, const char *name) {
  rwl->rwl_name = name;
  rwl->rwl_writer = NULL;
  rwl->rwl_readers = 0;
}

int rw_enter(struct rwlock *rwl, int flags) {
  KERNEL_ASSERT_LOCKED();
  if ((flags & RW_OPMASK) == RW_WRITE) {
    while (rwl->rwl_writer != NULL || rwl->rwl_readers != 0) {
      if (flags & RW_NOSLEEP) {
        return EBUSY;
      }
      tsleep_nsec(rwl, PLOCK, rwl->rwl_name, INFSLP);
      if (flags & RW_SLEEPFAIL) {
        return EAGAIN;
      }
    }
    rwl->rwl_writer = RW_HELD_BY_WRITER;
  } else {
    while (rwl->rwl_writer != NULL) {
      if (flags & RW_NOSLEEP) {
        return EBUSY;
      }
      tsleep_nsec(rwl, PLOCK, rwl->rwl_name, INFSLP);
      if (flags & RW_SLEEPFAIL) {
        return EAGAIN;
      }
    }
    ++rwl->rwl_readers;
  }
  return 0;
}

void rw_enter_write(struct rwlock *rwl) { rw_enter(rwl, RW_WRITE); }
void rw_enter_read(struct rwlock *rwl) { rw_enter(rwl, RW_READ); }

void rw_exit(struct rwlock *rwl) {
  if (rwl->rwl_writer != NULL) {
    rwl->rwl_writer = NULL;
  } else {
    KASSERT(rwl->rwl_readers > 0);
    --rwl->rwl_readers;
  }
  wakeup(rwl);
}

void rw_exit_write(struct rwlock *rwl) { rw_exit(rwl); }
void rw_exit_read(struct rwlock *rwl) { rw_exit(rwl); }

int rw_status(struct rwlock *rwl) {
  if (rwl->rwl_writer != NULL) {
    return RW_WRITE;
  }
  return rwl->rwl_readers != 0 ? RW_READ : 0;
}

void rw_assert_wrlock(struct rwlock *rwl) { KASSERT(rwl->rwl_writer != NULL); }
void rw_assert_rdlock(struct rwlock *rwl) { KASSERT(rwl->rwl_readers != 0); }
void rw_assert_anylock(struct rwlock *rwl) { KASSERT(rw_status(rwl) != 0); }
void rw_assert_unlocked(struct rwlock *rwl) { KASSERT(rw_status(rwl) == 0); }

void refcnt_init(struct refcnt *r) {
  r->r_refs = 1;
  r->r_traceidx = 0;
}

void refcnt_init_trace(struct refcnt *r, int index) {
  refcnt_init(r);
  r->r_traceidx = index;
}

void refcnt_take(struct refcnt *r) {
  KASSERT(r->r_refs != 0);
  ++r->r_refs;
}

int refcnt_rele(struct refcnt *r) {
  KASSERT(r->r_refs != 0);
  return --r->r_refs == 0;
}

void refcnt_rele_wake(struct refcnt *r) {
  if (refcnt_rele(r)) {
    wakeup(r);
  }
}

void refcnt_finalize(struct refcnt *r, const char *message) {
  if (refcnt_rele(r)) {
    return;
  }
  while (r->r_refs != 0) {
    tsleep_nsec(r, PWAIT, message, INFSLP);
  }
}

int refcnt_shared(struct refcnt *r) { return r->r_refs > 1; }
unsigned int refcnt_read(struct refcnt *r) { return r->r_refs; }
