/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   <pthread.h> -- kernel-owned, not generated from llvm-libc
 **********************************************************/
/*
 * Every other libc header in this build is generated from llvm-libc's YAML by
 * hdrgen (see external/meson.build). This one cannot be: llvm-libc's
 * pthread_mutex_t is llvm-libc-types/__mutex_type.h, whose body is
 *
 *     #ifdef __linux__
 *       __futex_word __ftxw;
 *     #else
 *       #error "Mutex type not defined for the target platform."
 *     #endif
 *
 * and pthread_once_t is the same story. llvm-libc's threading is futex-based
 * throughout and simply has no non-Linux instantiation; its portable fallback,
 * LIBC_THREAD_MODE_SINGLE, turns every mutex into a no-op that guards nothing.
 * That would be a step backwards from the musl this replaces, which at least
 * did an atomic compare-exchange, and it is plainly wrong for a kernel that is
 * SMP with a preemptive scheduler.
 *
 * So the kernel owns the whole interface. The types below are laid out for the
 * implementation in kernel/runtime/pthread.cpp and are not compatible with any
 * other libc's -- which does not matter, because nothing here is linked against
 * one.
 *
 * The surface is deliberately only what libc++ 22 uses via
 * libcxx/include/__thread/support/pthread.h. It is not a POSIX implementation
 * and should not grow into one by accident: add to it only when a real call
 * site appears.
 */
#pragma once
/* __BEGIN_C_DECLS / __END_C_DECLS / __restrict, shared with the generated
 * headers so this one behaves identically under C and C++. */
#include <__llvm-libc-common.h>
#include <time.h>

__BEGIN_C_DECLS

/*
 * All four lock types are plain words operated on with the compiler's atomic
 * builtins. They are POD and zero-initialisable, which is what lets the
 * PTHREAD_*_INITIALIZER macros below be simple aggregate initialisers, which
 * libc++ relies on for its constinit globals.
 */

typedef struct {
  int __state; /* 0 unlocked, 1 locked */
  int __recursive;
  unsigned long __owner;
  unsigned long __count; /* recursion depth when __recursive */
} pthread_mutex_t;

#define PTHREAD_MUTEX_INITIALIZER {0, 0, 0, 0}

typedef unsigned int pthread_mutexattr_t;

#define PTHREAD_MUTEX_NORMAL 0
#define PTHREAD_MUTEX_RECURSIVE 1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT PTHREAD_MUTEX_NORMAL

/*
 * Condition variables are a sequence counter plus a waiter count. A waiter
 * samples the sequence, drops the mutex, and waits for the sequence to move.
 * There is no wait queue: see kernel/runtime/pthread.cpp for why that is
 * adequate here and what it would cost to do better.
 */
typedef struct {
  unsigned int __sequence;
  int __waiters;
} pthread_cond_t;

#define PTHREAD_COND_INITIALIZER {0, 0}

typedef unsigned int pthread_condattr_t;

/*
 * A reader/writer lock as a single count: 0 free, -1 held for writing, n > 0
 * held by n readers.
 */
typedef struct {
  int __state;
} pthread_rwlock_t;

#define PTHREAD_RWLOCK_INITIALIZER {0}

typedef int pthread_once_t;

#define PTHREAD_ONCE_INIT 0

typedef unsigned long pthread_t;
typedef unsigned int pthread_key_t;

/*
 * Declared but never defined, on purpose. libc++'s __thread/support/pthread.h
 * names pthread_create in __libcpp_thread_create, so the declaration has to
 * exist for <thread> to parse -- but std::thread's constructor is a template
 * that nothing here instantiates, so the symbol is never referenced. The
 * vendored musl was in exactly the same position: its pthread_create.c was not
 * in the old source list either.
 *
 * Calling it is therefore a link error rather than a crash, which is the right
 * outcome: mapping a libc++ thread onto Kernel::Thread is a design decision,
 * not a shim.
 */
typedef struct {
  int __unused;
} pthread_attr_t;

int pthread_mutex_init(pthread_mutex_t *__restrict, const pthread_mutexattr_t *__restrict);
int pthread_mutex_destroy(pthread_mutex_t *);
int pthread_mutex_lock(pthread_mutex_t *);
int pthread_mutex_trylock(pthread_mutex_t *);
int pthread_mutex_unlock(pthread_mutex_t *);

int pthread_mutexattr_init(pthread_mutexattr_t *);
int pthread_mutexattr_destroy(pthread_mutexattr_t *);
int pthread_mutexattr_settype(pthread_mutexattr_t *__restrict, int);

int pthread_cond_init(pthread_cond_t *__restrict, const pthread_condattr_t *__restrict);
int pthread_cond_destroy(pthread_cond_t *);
int pthread_cond_wait(pthread_cond_t *__restrict, pthread_mutex_t *__restrict);
int pthread_cond_timedwait(pthread_cond_t *__restrict, pthread_mutex_t *__restrict,
                           const struct timespec *__restrict);
int pthread_cond_signal(pthread_cond_t *);
int pthread_cond_broadcast(pthread_cond_t *);

int pthread_rwlock_rdlock(pthread_rwlock_t *);
int pthread_rwlock_wrlock(pthread_rwlock_t *);
int pthread_rwlock_unlock(pthread_rwlock_t *);

int pthread_once(pthread_once_t *, void (*)(void));

pthread_t pthread_self(void);
int pthread_create(pthread_t *__restrict, const pthread_attr_t *__restrict, void *(*)(void *),
                   void *__restrict);
int pthread_join(pthread_t, void **);
int pthread_detach(pthread_t);

/*
 * llvm-libc's own two extensions, which libc++ reaches for because this build
 * says its C library is llvm-libc. A pthread_t is already the thread id here,
 * so the "unique" id and the handle are the same number.
 */
typedef unsigned long pthread_id_np_t;

pthread_id_np_t pthread_getthreadid_np(void);
int pthread_getunique_np(const pthread_t *__restrict, pthread_id_np_t *__restrict);

int pthread_key_create(pthread_key_t *, void (*)(void *));
int pthread_key_delete(pthread_key_t);
void *pthread_getspecific(pthread_key_t);
int pthread_setspecific(pthread_key_t, const void *);

__END_C_DECLS
