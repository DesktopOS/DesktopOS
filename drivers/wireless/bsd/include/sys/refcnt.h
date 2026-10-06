/*
 * refcnt(9). Counts change under the kernel lock; refcnt_finalize sleeps until the last release.
 */
#ifndef _SYS_REFCNT_H_
#define _SYS_REFCNT_H_

#include <sys/types.h>

struct refcnt {
  unsigned int r_refs;
  int r_traceidx;
};

#define REFCNT_INITIALIZER() {1, 0}

void refcnt_init(struct refcnt *);
void refcnt_init_trace(struct refcnt *, int);
void refcnt_take(struct refcnt *);
int refcnt_rele(struct refcnt *);
void refcnt_rele_wake(struct refcnt *);
void refcnt_finalize(struct refcnt *, const char *);
int refcnt_shared(struct refcnt *);
unsigned int refcnt_read(struct refcnt *);

#endif
