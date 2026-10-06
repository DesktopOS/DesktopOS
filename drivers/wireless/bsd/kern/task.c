/*
 * task(9). Each queue's threads run its tasks in order, holding the kernel lock; a task may sleep,
 * which lets the queue's other threads, if it has any, and everything else run.
 */
#include <sys/malloc.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/task.h>

#include "bsd.h"
#include "host.h"

struct taskq {
  const char *tq_name;
  struct task_list tq_worklist;
  unsigned int tq_threads;
  unsigned int tq_running;

  /* Bumped after each task, so a barrier knows when the tasks ahead of it have finished. */
  uint64_t tq_completed;
  uint64_t tq_queued;
};

static struct taskq taskq_sys = {"systq", TAILQ_HEAD_INITIALIZER(taskq_sys.tq_worklist), 1, 0, 0,
                                 0};
static struct taskq taskq_sys_mp = {
    "systqmp", TAILQ_HEAD_INITIALIZER(taskq_sys_mp.tq_worklist), 1, 0, 0, 0};
static struct taskq taskq_net = {"softnet", TAILQ_HEAD_INITIALIZER(taskq_net.tq_worklist), 1, 0, 0,
                                 0};

struct taskq *const systq = &taskq_sys;
struct taskq *const systqmp = &taskq_sys_mp;
struct taskq *const net_tq_default = &taskq_net;

static void taskq_thread(void *argument) {
  struct taskq *tq = argument;
  for (;;) {
    struct task *t = TAILQ_FIRST(&tq->tq_worklist);
    if (t == NULL) {
      bsd_host_sleep(tq, 0);
      continue;
    }
    TAILQ_REMOVE(&tq->tq_worklist, t, t_entry);
    t->t_flags &= ~TASK_ONQUEUE;
    ++tq->tq_running;
    t->t_func(t->t_arg);
    --tq->tq_running;
    ++tq->tq_completed;
    wakeup(&tq->tq_completed);
  }
}

static int taskq_start(struct taskq *tq) {
  for (unsigned int i = 0; i < tq->tq_threads; ++i) {
    if (bsd_host_thread(taskq_thread, tq, tq->tq_name) != 0) {
      return -1;
    }
  }
  return 0;
}

int bsd_taskq_start(void) {
  if (taskq_start(systq) != 0 || taskq_start(systqmp) != 0 || taskq_start(net_tq_default) != 0) {
    return -1;
  }
  return 0;
}

struct taskq *taskq_create(const char *name, unsigned int threads, int ipl, unsigned int flags) {
  (void)ipl;
  (void)flags;
  struct taskq *tq = malloc(sizeof(*tq), M_DEVBUF, M_WAITOK | M_ZERO);
  tq->tq_name = name;
  TAILQ_INIT(&tq->tq_worklist);
  tq->tq_threads = threads == 0 ? 1 : threads;
  if (taskq_start(tq) != 0) {
    free(tq, M_DEVBUF, sizeof(*tq));
    return NULL;
  }
  return tq;
}

/* Threads cannot be stopped from outside; a queue lives as long as the program. */
void taskq_destroy(struct taskq *tq) { (void)tq; }

void task_set(struct task *t, void (*function)(void *), void *argument) {
  t->t_func = function;
  t->t_arg = argument;
  t->t_flags = 0;
}

int task_add(struct taskq *tq, struct task *t) {
  KERNEL_ASSERT_LOCKED();
  if (t->t_flags & TASK_ONQUEUE) {
    return 0;
  }
  t->t_flags |= TASK_ONQUEUE;
  TAILQ_INSERT_TAIL(&tq->tq_worklist, t, t_entry);
  ++tq->tq_queued;
  wakeup_one(tq);
  return 1;
}

int task_del(struct taskq *tq, struct task *t) {
  KERNEL_ASSERT_LOCKED();
  if (!(t->t_flags & TASK_ONQUEUE)) {
    return 0;
  }
  TAILQ_REMOVE(&tq->tq_worklist, t, t_entry);
  t->t_flags &= ~TASK_ONQUEUE;
  --tq->tq_queued;
  return 1;
}

/* Waits until every task queued before the call has run, as OpenBSD's barrier does. */
void taskq_barrier(struct taskq *tq) {
  uint64_t target = tq->tq_queued;
  while (tq->tq_completed < target) {
    tsleep_nsec(&tq->tq_completed, PWAIT, "tqbar", INFSLP);
  }
}

void taskq_del_barrier(struct taskq *tq, struct task *t) {
  if (!task_del(tq, t)) {
    taskq_barrier(tq);
  }
}
