/*
 * timeout(9). One thread runs every handler, in deadline order, holding the kernel lock, as
 * OpenBSD's softclock does. Deadlines are in host uptime, so they follow the host's clock and not
 * a tick counter.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/timeout.h>

#include "bsd.h"
#include "host.h"

static TAILQ_HEAD(, timeout) timeout_queue = TAILQ_HEAD_INITIALIZER(timeout_queue);

/* The handler running now, which a barrier waits for. */
static struct timeout *timeout_running;

static void timeout_insert(struct timeout *to) {
  struct timeout *after;
  TAILQ_FOREACH(after, &timeout_queue, to_list) {
    if (after->to_deadline > to->to_deadline) {
      TAILQ_INSERT_BEFORE(after, to, to_list);
      return;
    }
  }
  TAILQ_INSERT_TAIL(&timeout_queue, to, to_list);
}

static void timeout_thread(void *argument) {
  (void)argument;
  for (;;) {
    struct timeout *to = TAILQ_FIRST(&timeout_queue);
    if (to == NULL) {
      bsd_host_sleep(&timeout_queue, 0);
      continue;
    }
    uint64_t now = bsd_host_uptime();
    if (to->to_deadline > now) {
      bsd_host_sleep(&timeout_queue, to->to_deadline - now);
      continue;
    }
    TAILQ_REMOVE(&timeout_queue, to, to_list);
    to->to_flags &= ~TIMEOUT_ONQUEUE;
    to->to_flags |= TIMEOUT_TRIGGERED;
    timeout_running = to;
    to->to_func(to->to_arg);
    timeout_running = NULL;
    wakeup(&timeout_running);
  }
}

int bsd_timeout_start(void) { return bsd_host_thread(timeout_thread, NULL, "softclock"); }

void timeout_set(struct timeout *to, void (*function)(void *), void *argument) {
  timeout_set_flags(to, function, argument, KCLOCK_NONE, 0);
}

void timeout_set_flags(struct timeout *to, void (*function)(void *), void *argument, int kclock,
                       int flags) {
  memset(to, 0, sizeof(*to));
  to->to_func = function;
  to->to_arg = argument;
  to->to_kclock = kclock;
  to->to_flags = flags | TIMEOUT_INITIALIZED;
}

void timeout_set_proc(struct timeout *to, void (*function)(void *), void *argument) {
  timeout_set_flags(to, function, argument, KCLOCK_NONE, TIMEOUT_PROC);
}

int timeout_add_nsec(struct timeout *to, uint64_t nanoseconds) {
  KERNEL_ASSERT_LOCKED();
  KASSERT(to->to_flags & TIMEOUT_INITIALIZED);
  int added = 1;
  if (to->to_flags & TIMEOUT_ONQUEUE) {
    TAILQ_REMOVE(&timeout_queue, to, to_list);
    added = 0;
  }
  to->to_deadline = bsd_host_uptime() + nanoseconds;
  to->to_flags = (to->to_flags | TIMEOUT_ONQUEUE) & ~TIMEOUT_TRIGGERED;
  timeout_insert(to);
  if (TAILQ_FIRST(&timeout_queue) == to) {
    wakeup(&timeout_queue);
  }
  return added;
}

/* A timeout of zero ticks runs on the next tick in OpenBSD; here, at the next opportunity. */
int timeout_add(struct timeout *to, int ticks_) {
  return timeout_add_nsec(to, ticks_ > 0 ? (uint64_t)ticks_ * (1000000000ULL / hz) : 0);
}

int timeout_add_tv(struct timeout *to, const struct timeval *tv) {
  return timeout_add_nsec(to, SEC_TO_NSEC(tv->tv_sec) + USEC_TO_NSEC(tv->tv_usec));
}

int timeout_add_sec(struct timeout *to, int seconds) {
  return timeout_add_nsec(to, SEC_TO_NSEC(seconds));
}

int timeout_add_msec(struct timeout *to, uint64_t milliseconds) {
  return timeout_add_nsec(to, MSEC_TO_NSEC(milliseconds));
}

int timeout_add_usec(struct timeout *to, uint64_t microseconds) {
  return timeout_add_nsec(to, USEC_TO_NSEC(microseconds));
}

int timeout_abs_ts(struct timeout *to, const struct timespec *ts) {
  uint64_t deadline = SEC_TO_NSEC(ts->tv_sec) + (uint64_t)ts->tv_nsec;
  uint64_t now = bsd_host_uptime();
  return timeout_add_nsec(to, deadline > now ? deadline - now : 0);
}

int timeout_del(struct timeout *to) {
  KERNEL_ASSERT_LOCKED();
  int removed = 0;
  if (to->to_flags & TIMEOUT_ONQUEUE) {
    TAILQ_REMOVE(&timeout_queue, to, to_list);
    to->to_flags &= ~TIMEOUT_ONQUEUE;
    removed = 1;
  }
  to->to_flags &= ~TIMEOUT_TRIGGERED;
  return removed;
}

void timeout_barrier(struct timeout *to) {
  while (timeout_running == to) {
    tsleep_nsec(&timeout_running, PWAIT, "tmobar", INFSLP);
  }
}

int timeout_del_barrier(struct timeout *to) {
  int removed = timeout_del(to);
  if (!removed) {
    timeout_barrier(to);
  }
  return removed;
}
