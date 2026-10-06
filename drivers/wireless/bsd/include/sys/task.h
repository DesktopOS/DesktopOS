/*
 * task(9). Each task queue has its own thread, which runs tasks holding the kernel lock, so a task
 * may sleep as OpenBSD's may.
 */
#ifndef _SYS_TASK_H_
#define _SYS_TASK_H_

#include <sys/queue.h>

struct taskq;

struct task {
  TAILQ_ENTRY(task) t_entry;
  void (*t_func)(void *);
  void *t_arg;
  unsigned int t_flags;
};

#define TASK_ONQUEUE 1
#define TASK_BARRIER 2

TAILQ_HEAD(task_list, task);

#define TASKQ_MPSAFE (1 << 0)
#define TASK_INITIALIZER(_f, _a) {{NULL, NULL}, (_f), (_a), 0}

extern struct taskq *const systq;
extern struct taskq *const systqmp;
extern struct taskq *const net_tq_default;

struct taskq *taskq_create(const char *, unsigned int, int, unsigned int);
void taskq_destroy(struct taskq *);
void taskq_barrier(struct taskq *);
void taskq_del_barrier(struct taskq *, struct task *);
void task_set(struct task *, void (*)(void *), void *);
int task_add(struct taskq *, struct task *);
int task_del(struct taskq *, struct task *);
#define task_pending(t) ((t)->t_flags & TASK_ONQUEUE)

#endif
