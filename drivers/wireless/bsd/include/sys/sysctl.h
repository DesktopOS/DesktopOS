/*
 * The sysctl handlers net80211 and the mbuf code define are compiled but never registered.
 */
#ifndef _SYS_SYSCTL_H_
#define _SYS_SYSCTL_H_

#include <sys/types.h>

struct sysctl_bounded_args {
  int mib;
  int *var;
  int minimum;
  int maximum;
};

#define CTL_MAXNAME 24
#define SYSCTL_INT_READONLY 1, 0

int sysctl_int(void *, size_t *, void *, size_t, int *);
int sysctl_rdint(void *, size_t *, void *, int);
int sysctl_int_bounded(void *, size_t *, void *, size_t, int *, int, int);
int sysctl_bounded_arr(const struct sysctl_bounded_args *, unsigned int, int *, unsigned int,
                       void *, size_t *, void *, size_t);
int sysctl_rdstruct(void *, size_t *, void *, const void *, size_t);
int sysctl_struct(void *, size_t *, void *, size_t, void *, size_t);

#endif
