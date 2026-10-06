/*
 * percpu(9) counters as one array: there is one context at a time under the kernel lock.
 */
#ifndef _SYS_PERCPU_H_
#define _SYS_PERCPU_H_

#include <sys/types.h>

struct cpumem;
struct counters_ref;

struct cpumem *counters_alloc(unsigned int);
struct cpumem *counters_alloc_ncpus(struct cpumem *, unsigned int);
void counters_free(struct cpumem *, unsigned int);
void counters_read(struct cpumem *, uint64_t *, unsigned int, uint64_t *);
void counters_zero(struct cpumem *, unsigned int);
uint64_t *counters_enter(struct counters_ref *, struct cpumem *);
void counters_leave(struct counters_ref *, struct cpumem *);
void counters_inc(struct cpumem *, unsigned int);
void counters_dec(struct cpumem *, unsigned int);
void counters_add(struct cpumem *, unsigned int, uint64_t);
void counters_pkt(struct cpumem *, unsigned int, unsigned int, uint64_t);

struct counters_ref {
  uint64_t *c;
};

#define CPUMEM_BOOT_INITIALIZER(name) {NULL}
#define COUNTERS_BOOT_MEMORY(name, n) static uint64_t name[n]
#define COUNTERS_BOOT_INITIALIZER(name) {NULL}

#endif
