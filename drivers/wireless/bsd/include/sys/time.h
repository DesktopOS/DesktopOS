/*
 * Time values, and the kernel's clock reads over the host's clocks.
 */
#ifndef _SYS_TIME_H_
#define _SYS_TIME_H_

#include <sys/types.h>

struct timeval {
  time_t tv_sec;
  suseconds_t tv_usec;
};

struct timespec {
  time_t tv_sec;
  long tv_nsec;
};

#define timerclear(tvp) (tvp)->tv_sec = (tvp)->tv_usec = 0
#define timerisset(tvp) ((tvp)->tv_sec || (tvp)->tv_usec)
#define timercmp(tvp, uvp, cmp)                                                                    \
  (((tvp)->tv_sec == (uvp)->tv_sec) ? ((tvp)->tv_usec cmp(uvp)->tv_usec)                           \
                                    : ((tvp)->tv_sec cmp(uvp)->tv_sec))
#define timeradd(tvp, uvp, vvp)                                                                    \
  do {                                                                                             \
    (vvp)->tv_sec = (tvp)->tv_sec + (uvp)->tv_sec;                                                 \
    (vvp)->tv_usec = (tvp)->tv_usec + (uvp)->tv_usec;                                              \
    if ((vvp)->tv_usec >= 1000000) {                                                               \
      (vvp)->tv_sec++;                                                                             \
      (vvp)->tv_usec -= 1000000;                                                                   \
    }                                                                                              \
  } while (0)
#define timersub(tvp, uvp, vvp)                                                                    \
  do {                                                                                             \
    (vvp)->tv_sec = (tvp)->tv_sec - (uvp)->tv_sec;                                                 \
    (vvp)->tv_usec = (tvp)->tv_usec - (uvp)->tv_usec;                                              \
    if ((vvp)->tv_usec < 0) {                                                                      \
      (vvp)->tv_sec--;                                                                             \
      (vvp)->tv_usec += 1000000;                                                                   \
    }                                                                                              \
  } while (0)

#define SEC_TO_NSEC(s) ((uint64_t)(s) * 1000000000ULL)
#define MSEC_TO_NSEC(m) ((uint64_t)(m) * 1000000ULL)
#define USEC_TO_NSEC(u) ((uint64_t)(u) * 1000ULL)
#define INFSLP UINT64_MAX
#ifndef UINT64_MAX
#define UINT64_MAX 0xffffffffffffffffULL
#endif

#define NSEC_TO_TIMEVAL(ns, tv)                                                                    \
  ((tv)->tv_sec = (ns) / 1000000000, (tv)->tv_usec = ((ns) % 1000000000) / 1000)
#define USEC_TO_TIMEVAL(us, tv) ((tv)->tv_sec = (us) / 1000000, (tv)->tv_usec = (us) % 1000000)

#ifdef _KERNEL
void microboottime(struct timeval *);
int ratecheck(struct timeval *, const struct timeval *);
int ppsratecheck(struct timeval *, int *, int);
void getmicrouptime(struct timeval *);
void microuptime(struct timeval *);
void getmicrotime(struct timeval *);
void microtime(struct timeval *);
void nanouptime(struct timespec *);
void getnanouptime(struct timespec *);
void nanotime(struct timespec *);
time_t getuptime(void);
time_t gettime(void);
uint64_t nsecuptime(void);
uint64_t getnsecuptime(void);
#endif

#endif
