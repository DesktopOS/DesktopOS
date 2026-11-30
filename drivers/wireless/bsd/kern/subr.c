/*
 * The OpenBSD kernel's small services: strings, the console, assertions, random numbers, clocks,
 * memory, pools and counters, over the host boundary. See drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/percpu.h>
#include <sys/pool.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/syslog.h>
#include <sys/time.h>
#include <uvm/uvm_extern.h>

#include "host.h"

static struct proc proc0;
struct proc *bsd_curproc = &proc0;

int hz = 100;
int tick = 1000000 / 100;
int tickfix = 0;
long bsd_physmem = 0;

/* What the mbuf code expects the kernel's configuration to have set: 32768 2 KiB clusters. */
long nmbclust = 32768;

const struct kmem_pa_mode kp_dma_contig;
const struct kmem_pa_mode kp_dma;
const struct kmem_pa_mode kp_dma_zero;
const struct kmem_pa_mode kp_zero;
const struct kmem_pa_mode kp_none;
const struct kmem_pa_mode kp_mbuf_contig;

struct pool_allocator pool_allocator_single = {NULL, NULL, PAGE_SIZE};
struct pool_allocator pool_allocator_multi = {NULL, NULL, PAGE_SIZE};

size_t bsd_strlcpy(char *destination, const char *source, size_t size) {
  size_t length = strlen(source);
  if (size != 0) {
    size_t copied = length < size - 1 ? length : size - 1;
    memcpy(destination, source, copied);
    destination[copied] = '\0';
  }
  return length;
}

size_t bsd_strlcat(char *destination, const char *source, size_t size) {
  size_t used = bsd_strnlen(destination, size);
  if (used == size) {
    return size + strlen(source);
  }
  return used + bsd_strlcpy(destination + used, source, size - used);
}

size_t bsd_strnlen(const char *text, size_t limit) {
  size_t length = 0;
  while (length < limit && text[length] != '\0') {
    ++length;
  }
  return length;
}

void bsd_explicit_bzero(void *buffer, size_t size) {
  volatile unsigned char *bytes = buffer;
  while (size--) {
    *bytes++ = 0;
  }
}

int bsd_timingsafe_bcmp(const void *left, const void *right, size_t size) {
  const unsigned char *a = left, *b = right;
  unsigned char difference = 0;
  for (size_t i = 0; i < size; ++i) {
    difference |= a[i] ^ b[i];
  }
  return difference != 0;
}

/*
 * The console. OpenBSD code prints a line in pieces, so text collects until a newline. Everything
 * printing holds the kernel lock, which guards the buffer.
 */
static char console_line[512];
static size_t console_used;
static int console_level = LOG_INFO;

static void console_put(int level, const char *text) {
  for (; *text != '\0'; ++text) {
    if (console_used == 0) {
      console_level = level;
    }
    if (*text == '\n' || console_used == sizeof(console_line) - 1) {
      console_line[console_used] = '\0';
      bsd_host_log(console_level, console_line);
      console_used = 0;
      if (*text == '\n') {
        continue;
      }
    }
    console_line[console_used++] = *text;
  }
}

int bsd_vprintf(const char *format, va_list arguments) {
  char text[512];
  int length = vsnprintf(text, sizeof(text), format, arguments);
  console_put(LOG_INFO, text);
  return length;
}

int bsd_printf(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  int length = bsd_vprintf(format, arguments);
  va_end(arguments);
  return length;
}

int bsd_debugf(const char *format, ...) {
  char text[512];
  va_list arguments;
  va_start(arguments, format);
  int length = vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  console_put(LOG_DEBUG, text);
  return length;
}

void bsd_log(int level, const char *format, ...) {
  char text[512];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  console_put(level, text);
}

void bsd_panic(const char *format, ...) {
  char text[512];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  bsd_host_panic(text);
}

void bsd_assert_failed(const char *file, const char *function, int line, const char *expression) {
  bsd_panic("kernel assertion \"%s\" failed: file \"%s\", line %d, function %s", expression, file,
            line, function);
}

uint32_t bsd_arc4random(void) {
  uint32_t value;
  bsd_host_random(&value, sizeof(value));
  return value;
}

void bsd_arc4random_buf(void *buffer, size_t size) { bsd_host_random(buffer, size); }

uint32_t bsd_arc4random_uniform(uint32_t bound) {
  if (bound < 2) {
    return 0;
  }
  /* Rejects the values that would bias the remainder, as OpenBSD's does. */
  uint32_t minimum = -bound % bound;
  for (;;) {
    uint32_t value = bsd_arc4random();
    if (value >= minimum) {
      return value % bound;
    }
  }
}

int copyin(const void *user, void *kernel, size_t size) {
  memcpy(kernel, user, size);
  return 0;
}

int copyout(const void *kernel, void *user, size_t size) {
  memcpy(user, kernel, size);
  return 0;
}

int copyinstr(const void *user, void *kernel, size_t size, size_t *copied) {
  size_t length = bsd_strnlen(user, size);
  if (length == size) {
    return ENAMETOOLONG;
  }
  memcpy(kernel, user, length + 1);
  if (copied != NULL) {
    *copied = length + 1;
  }
  return 0;
}

/* The program decides who may configure the interface before it calls in. */
int suser(struct proc *p) {
  (void)p;
  return 0;
}

int bsd_ticks(void) { return (int)(bsd_host_uptime() / (1000000000ULL / 100)); }

void DELAY(int microseconds) {
  if (microseconds > 0) {
    bsd_host_delay((uint64_t)microseconds);
  }
}

static void to_timeval(uint64_t nanoseconds, struct timeval *tv) {
  tv->tv_sec = (time_t)(nanoseconds / 1000000000ULL);
  tv->tv_usec = (suseconds_t)((nanoseconds % 1000000000ULL) / 1000);
}

static void to_timespec(uint64_t nanoseconds, struct timespec *ts) {
  ts->tv_sec = (time_t)(nanoseconds / 1000000000ULL);
  ts->tv_nsec = (long)(nanoseconds % 1000000000ULL);
}

void microuptime(struct timeval *tv) { to_timeval(bsd_host_uptime(), tv); }
void getmicrouptime(struct timeval *tv) { to_timeval(bsd_host_uptime(), tv); }
void microtime(struct timeval *tv) { to_timeval(bsd_host_realtime(), tv); }
void getmicrotime(struct timeval *tv) { to_timeval(bsd_host_realtime(), tv); }
void nanouptime(struct timespec *ts) { to_timespec(bsd_host_uptime(), ts); }
void getnanouptime(struct timespec *ts) { to_timespec(bsd_host_uptime(), ts); }
void nanotime(struct timespec *ts) { to_timespec(bsd_host_realtime(), ts); }
time_t getuptime(void) { return (time_t)(bsd_host_uptime() / 1000000000ULL); }
time_t gettime(void) { return (time_t)(bsd_host_realtime() / 1000000000ULL); }
uint64_t nsecuptime(void) { return bsd_host_uptime(); }
uint64_t getnsecuptime(void) { return bsd_host_uptime(); }

void microboottime(struct timeval *tv) { to_timeval(bsd_host_realtime() - bsd_host_uptime(), tv); }

int ratecheck(struct timeval *last, const struct timeval *interval) {
  struct timeval now, since;
  getmicrouptime(&now);
  timersub(&now, last, &since);
  if (timercmp(&since, interval, >=) || (last->tv_sec == 0 && last->tv_usec == 0)) {
    *last = now;
    return 1;
  }
  return 0;
}

int ppsratecheck(struct timeval *last, int *count, int limit) {
  struct timeval now, since;
  getmicrouptime(&now);
  timersub(&now, last, &since);
  if (since.tv_sec >= 1 || (last->tv_sec == 0 && last->tv_usec == 0)) {
    *last = now;
    *count = 0;
  }
  if (limit < 0 || *count < limit) {
    ++*count;
    return 1;
  }
  return 0;
}

void *bsd_malloc(size_t size, int type, int flags) {
  (void)type;
  void *memory = bsd_host_allocate(size, (flags & M_ZERO) != 0);
  if (memory == NULL && (flags & M_WAITOK) && !(flags & M_CANFAIL)) {
    bsd_panic("malloc: out of memory allocating %zu bytes", size);
  }
  return memory;
}

void *bsd_mallocarray(size_t count, size_t size, int type, int flags) {
  if (size != 0 && count > SIZE_MAX / size) {
    if (flags & M_CANFAIL) {
      return NULL;
    }
    bsd_panic("mallocarray: %zu * %zu overflows", count, size);
  }
  return bsd_malloc(count * size, type, flags);
}

void bsd_free(void *memory, int type, size_t size) {
  (void)type;
  (void)size;
  bsd_host_free(memory);
}

void pool_init(struct pool *pp, size_t size, u_int align, int ipl, int flags, const char *wchan,
               struct pool_allocator *allocator) {
  (void)ipl;
  (void)flags;
  (void)allocator;
  memset(pp, 0, sizeof(*pp));
  pp->pr_size = (unsigned int)size;
  pp->pr_align = align;
  pp->pr_wchan = wchan;
  pp->pr_pgsize = PAGE_SIZE;
}

void pool_cache_init(struct pool *pp) { (void)pp; }
void pool_destroy(struct pool *pp) { (void)pp; }
void pool_setlowat(struct pool *pp, int count) { (void)pp, (void)count; }
void pool_sethiwat(struct pool *pp, int count) { (void)pp, (void)count; }
void pool_set_constraints(struct pool *pp, const struct kmem_pa_mode *mode) {
  pp->pr_dma = mode == &kp_dma_contig;
}
void pool_wakeup(struct pool *pp) { (void)pp; }
int pool_reclaim(struct pool *pp) { return (void)pp, 0; }

int pool_sethardlimit(struct pool *pp, u_int limit, const char *warning, int rate) {
  (void)warning;
  (void)rate;
  pp->pr_hardlimit = limit;
  return 0;
}

void *pool_get(struct pool *pp, int flags) {
  if (pp->pr_hardlimit != 0 && pp->pr_nout >= pp->pr_hardlimit) {
    return NULL;
  }
  void *item;
  if (pp->pr_dma) {
    uint64_t address;
    item = bsd_host_dma_allocate(pp->pr_size, pp->pr_align != 0 ? pp->pr_align : 1, &address);
  } else {
    item = bsd_host_allocate(pp->pr_size, (flags & PR_ZERO) != 0);
  }
  if (item == NULL && (flags & PR_WAITOK) && !(flags & PR_LIMITFAIL)) {
    bsd_panic("pool_get: %s out of memory", pp->pr_wchan);
  }
  if (item != NULL) {
    ++pp->pr_nout;
  }
  return item;
}

void pool_put(struct pool *pp, void *item) {
  --pp->pr_nout;
  if (pp->pr_dma) {
    bsd_host_dma_free(item, pp->pr_size);
  } else {
    bsd_host_free(item);
  }
}

/* One array of counters: everything counting holds the kernel lock. */
struct cpumem *counters_alloc(unsigned int count) {
  return bsd_host_allocate(count * sizeof(uint64_t), 1);
}

struct cpumem *counters_alloc_ncpus(struct cpumem *counters, unsigned int count) {
  return counters != NULL ? counters : counters_alloc(count);
}

void counters_free(struct cpumem *counters, unsigned int count) {
  (void)count;
  bsd_host_free(counters);
}

void counters_read(struct cpumem *counters, uint64_t *output, unsigned int count,
                   uint64_t *scratch) {
  (void)scratch;
  if (counters != NULL) {
    memcpy(output, counters, count * sizeof(uint64_t));
  } else {
    memset(output, 0, count * sizeof(uint64_t));
  }
}

void counters_zero(struct cpumem *counters, unsigned int count) {
  if (counters != NULL) {
    memset(counters, 0, count * sizeof(uint64_t));
  }
}

void counters_add(struct cpumem *counters, unsigned int which, uint64_t value) {
  if (counters != NULL) {
    ((uint64_t *)counters)[which] += value;
  }
}

void counters_inc(struct cpumem *counters, unsigned int which) { counters_add(counters, which, 1); }
void counters_dec(struct cpumem *counters, unsigned int which) {
  counters_add(counters, which, -1);
}

void counters_pkt(struct cpumem *counters, unsigned int packets, unsigned int bytes,
                  uint64_t size) {
  counters_add(counters, packets, 1);
  counters_add(counters, bytes, size);
}

/* No sysctl tree exists; the handlers that reach these are never registered. */
int sysctl_int(void *old, size_t *oldlen, void *new, size_t newlen, int *value) {
  (void)old, (void)oldlen, (void)new, (void)newlen, (void)value;
  return EOPNOTSUPP;
}

int sysctl_rdint(void *old, size_t *oldlen, void *new, int value) {
  (void)old, (void)oldlen, (void)new, (void)value;
  return EOPNOTSUPP;
}
