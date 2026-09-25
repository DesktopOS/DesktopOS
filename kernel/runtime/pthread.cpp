/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   pthread surface for libc++
 *   Desktop Kernel Core Component
 **********************************************************/
/*
 * The kernel's pthread implementation, behind the interface declared in
 * common-include/libc/pthread.h. llvm-libc provides no usable threading for this target: its
 * pthread types #error on anything but Linux, and its portable fallback makes every mutex a no-op
 * (see that header).
 *
 * Two rules shape this file:
 *
 *   No allocation, no exceptions, no kernel Objects. kernel::Semaphore is a heap-allocated,
 * reference counted Object, so using one here would make libc++'s static initialization depend on
 * libc++ being initialized. Everything is a plain word plus atomic builtins, which also keeps the
 *   PTHREAD_*_INITIALIZER aggregates valid.
 *
 *   Contended waits yield to the scheduler rather than spin. sleep(0) waits on a zero-length timer,
 *   which deschedules the caller and requeues it, the cheapest real block available. Spinning would
 *   livelock a uniprocessor boot, where the lock holder cannot run until the spinner yields.
 */
#include <kernel/process.h>
#include <kernel/processor.h>
#include <pthread.h>

namespace {

// Hand the CPU back while waiting for another thread to make progress.
void yield() { desktop::kernel::sleep(0); }

unsigned long currentThreadId() {
  // Thread::current() is null before the process manager starts, and static initializers that take
  // locks run then. Zero is a safe owner ID there, since that period is single-threaded.
  auto thread = desktop::kernel::Thread::current();
  return thread ? thread->getId() : 0;
}

} // namespace

extern "C" {

// Mutexes

int pthread_mutex_init(pthread_mutex_t *__restrict mutex,
                       const pthread_mutexattr_t *__restrict attr) {
  mutex->__state = 0;
  mutex->__recursive = (attr && (*attr == PTHREAD_MUTEX_RECURSIVE)) ? 1 : 0;
  mutex->__owner = 0;
  mutex->__count = 0;
  return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex) {
  mutex->__state = 0;
  return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *mutex) {
  unsigned long self = currentThreadId();

  if (mutex->__recursive && (mutex->__state != 0) &&
      (__atomic_load_n(&mutex->__owner, __ATOMIC_RELAXED) == self)) {
    ++mutex->__count;
    return 0;
  }

  int expected = 0;
  if (!__atomic_compare_exchange_n(&mutex->__state, &expected, 1, false, __ATOMIC_ACQUIRE,
                                   __ATOMIC_RELAXED)) {
    return EBUSY;
  }

  __atomic_store_n(&mutex->__owner, self, __ATOMIC_RELAXED);
  mutex->__count = 1;
  return 0;
}

int pthread_mutex_lock(pthread_mutex_t *mutex) {
  while (pthread_mutex_trylock(mutex) != 0) {
    yield();
  }

  return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *mutex) {
  if (mutex->__recursive && (--mutex->__count > 0)) {
    return 0;
  }

  mutex->__count = 0;
  __atomic_store_n(&mutex->__owner, 0UL, __ATOMIC_RELAXED);
  __atomic_store_n(&mutex->__state, 0, __ATOMIC_RELEASE);
  return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t *attr) {
  *attr = PTHREAD_MUTEX_DEFAULT;
  return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *) { return 0; }

int pthread_mutexattr_settype(pthread_mutexattr_t *__restrict attr, int type) {
  *attr = static_cast<pthread_mutexattr_t>(type);
  return 0;
}

// Condition variables use a sequence counter and polling, with no wait queue. A signal increments
// the counter and may wake several waiters.

int pthread_cond_init(pthread_cond_t *__restrict cond, const pthread_condattr_t *__restrict) {
  cond->__sequence = 0;
  cond->__waiters = 0;
  return 0;
}

int pthread_cond_destroy(pthread_cond_t *cond) {
  cond->__waiters = 0;
  return 0;
}

int pthread_cond_wait(pthread_cond_t *__restrict cond, pthread_mutex_t *__restrict mutex) {
  unsigned int seen = __atomic_load_n(&cond->__sequence, __ATOMIC_RELAXED);

  __atomic_fetch_add(&cond->__waiters, 1, __ATOMIC_RELAXED);
  pthread_mutex_unlock(mutex);

  while (__atomic_load_n(&cond->__sequence, __ATOMIC_ACQUIRE) == seen) {
    yield();
  }

  __atomic_fetch_sub(&cond->__waiters, 1, __ATOMIC_RELAXED);
  pthread_mutex_lock(mutex);
  return 0;
}

int pthread_cond_timedwait(pthread_cond_t *__restrict cond, pthread_mutex_t *__restrict mutex,
                           const struct timespec *__restrict) {
  // The timeout is ignored: honoring it needs a clock this layer does not otherwise use, and
  // nothing needs it. Waiting too long does not break the predicate loops libc++ generates.
  return pthread_cond_wait(cond, mutex);
}

int pthread_cond_signal(pthread_cond_t *cond) {
  __atomic_fetch_add(&cond->__sequence, 1U, __ATOMIC_RELEASE);
  return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond) { return pthread_cond_signal(cond); }

// Reader/writer locks
//
// __state is 0 when free, -1 when held for writing, and n when held by n readers. Writers get no
// priority, so a steady stream of readers can starve one; libc++ only uses these for
// std::shared_mutex, which nothing here instantiates.

int pthread_rwlock_rdlock(pthread_rwlock_t *lock) {
  for (;;) {
    int state = __atomic_load_n(&lock->__state, __ATOMIC_RELAXED);
    if ((state >= 0) && __atomic_compare_exchange_n(&lock->__state, &state, state + 1, false,
                                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      return 0;
    }

    yield();
  }
}

int pthread_rwlock_wrlock(pthread_rwlock_t *lock) {
  for (;;) {
    int expected = 0;
    if (__atomic_compare_exchange_n(&lock->__state, &expected, -1, false, __ATOMIC_ACQUIRE,
                                    __ATOMIC_RELAXED)) {
      return 0;
    }

    yield();
  }
}

int pthread_rwlock_unlock(pthread_rwlock_t *lock) {
  int state = __atomic_load_n(&lock->__state, __ATOMIC_RELAXED);
  if (state < 0) {
    __atomic_store_n(&lock->__state, 0, __ATOMIC_RELEASE);
  } else {
    __atomic_fetch_sub(&lock->__state, 1, __ATOMIC_RELEASE);
  }

  return 0;
}

// One-time initialization
//
// libc++ implements std::call_once with this, and it is the one primitive here that actually runs
// during boot.

// clang-tidy does not recognize that the atomic builtins below write through control.
int pthread_once(pthread_once_t *control, // NOLINT(readability-non-const-parameter)
                 void (*routine)(void)) {
  enum { kNotRun = 0, kRunning = 1, kComplete = 2 };

  int expected = kNotRun;
  if (__atomic_compare_exchange_n(control, &expected, kRunning, false, __ATOMIC_ACQUIRE,
                                  __ATOMIC_RELAXED)) {
    routine();
    __atomic_store_n(control, kComplete, __ATOMIC_RELEASE);
    return 0;
  }

  while (__atomic_load_n(control, __ATOMIC_ACQUIRE) != kComplete) {
    yield();
  }

  return 0;
}

// Thread identity and lifetime
//
// pthread_create is deliberately absent: nothing in the kernel calls it, and libc++'s std::thread
// constructor is a template that is never instantiated. Adding it would require deciding how a
// libc++ thread maps onto kernel::Thread.

pthread_t pthread_self(void) { return currentThreadId(); }

int pthread_join(pthread_t, void **) { return ENOSYS; }

int pthread_detach(pthread_t) { return ENOSYS; }

pthread_id_np_t pthread_getthreadid_np(void) { return currentThreadId(); }

int pthread_getunique_np(const pthread_t *__restrict thread, pthread_id_np_t *__restrict id) {
  *id = *thread;
  return 0;
}

// Thread-specific storage
//
// The kernel has no TLS runtime (no PT_TLS segment, no FS_BASE setup), which is also why
// kernel/runtime/cxa_exception_storage.cpp exists. So thread-specific data is process-wide here.
// libc++ uses a key for one thing, the thread_local destructor list behind __cxa_thread_atexit, and
// a single kernel-wide value behaves as a single-threaded program expects.
//
// If kernel TLS is ever implemented, this file and cxa_exception_storage.cpp must change together.

namespace {

constexpr unsigned kMaxKeys = 64;

void *KeyValues[kMaxKeys];
void (*KeyDestructors[kMaxKeys])(void *);
unsigned NextKey;

} // namespace

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *)) {
  unsigned index = __atomic_fetch_add(&NextKey, 1U, __ATOMIC_RELAXED);
  if (index >= kMaxKeys) {
    return EAGAIN;
  }

  KeyValues[index] = nullptr;
  KeyDestructors[index] = destructor;
  *key = index;
  return 0;
}

int pthread_key_delete(pthread_key_t key) {
  if (key >= kMaxKeys) {
    return EINVAL;
  }

  KeyValues[key] = nullptr;
  KeyDestructors[key] = nullptr;
  return 0;
}

void *pthread_getspecific(pthread_key_t key) { return (key < kMaxKeys) ? KeyValues[key] : nullptr; }

int pthread_setspecific(pthread_key_t key, const void *value) {
  if (key >= kMaxKeys) {
    return EINVAL;
  }

  KeyValues[key] = const_cast<void *>(value);
  return 0;
}

} // extern "C"
