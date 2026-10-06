/*
 * pool(9) over the host's heap: each item is its own allocation. A pool constrained to memory a
 * device can reach, as the mbuf pools are, allocates from the host's DMA allocator instead.
 */
#ifndef _SYS_POOL_H_
#define _SYS_POOL_H_

#include <sys/types.h>

#define PR_WAITOK 0x0001
#define PR_NOWAIT 0x0002
#define PR_LIMITFAIL 0x0004
#define PR_ZERO 0x0008
#define PR_WANTED 0x0100
#define PR_RWLOCK 0x0010

struct pool;

struct pool_allocator {
  void *(*pa_alloc)(struct pool *, int, int *);
  void (*pa_free)(struct pool *, void *);
  size_t pa_pagesz;
};

struct kmem_pa_mode;

struct pool {
  const char *pr_wchan;
  unsigned int pr_size;
  unsigned int pr_align;
  unsigned int pr_nout;
  unsigned int pr_hardlimit;
  unsigned int pr_pgsize;
  int pr_dma;
};

extern struct pool_allocator pool_allocator_single;
extern struct pool_allocator pool_allocator_multi;

void pool_init(struct pool *, size_t, u_int, int, int, const char *, struct pool_allocator *);
void pool_cache_init(struct pool *);
void pool_destroy(struct pool *);
void pool_setlowat(struct pool *, int);
void pool_sethiwat(struct pool *, int);
int pool_sethardlimit(struct pool *, u_int, const char *, int);
void pool_set_constraints(struct pool *, const struct kmem_pa_mode *);
void *pool_get(struct pool *, int);
void pool_put(struct pool *, void *);
void pool_wakeup(struct pool *);
int pool_reclaim(struct pool *);

#endif
