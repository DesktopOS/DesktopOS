/*
 * rwlock(9). Unlike a mutex, OpenBSD code sleeps holding these (iwm holds its ioctl lock across
 * firmware commands), so a holder can lose the kernel lock and another thread must then wait.
 */
#ifndef _SYS_RWLOCK_H_
#define _SYS_RWLOCK_H_

#include <sys/types.h>

struct rwlock {
  const char *rwl_name;
  void *rwl_writer;
  unsigned int rwl_readers;
};

#define RW_WRITE 0x0001UL
#define RW_READ 0x0002UL
#define RW_DOWNGRADE 0x0004UL
#define RW_OPMASK 0x0007UL
#define RW_INTR 0x0010UL
#define RW_SLEEPFAIL 0x0020UL
#define RW_NOSLEEP 0x0040UL
#define RW_RECURSEFAIL 0x0080UL
#define RW_DUPOK 0x0100UL

#define RW_WRITE_OTHER 0x0100
#define RW_LOCKED 0x0200

#define RWLOCK_INITIALIZER(name) {(name), 0, 0}

void rw_init(struct rwlock *, const char *);
#define rw_init_flags(rwl, name, flags) rw_init(rwl, name)
void rw_enter_read(struct rwlock *);
void rw_enter_write(struct rwlock *);
void rw_exit_read(struct rwlock *);
void rw_exit_write(struct rwlock *);
void rw_exit(struct rwlock *);
int rw_enter(struct rwlock *, int);
int rw_status(struct rwlock *);
void rw_assert_wrlock(struct rwlock *);
void rw_assert_rdlock(struct rwlock *);
void rw_assert_anylock(struct rwlock *);
void rw_assert_unlocked(struct rwlock *);

#endif
