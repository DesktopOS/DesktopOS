/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   pthread surface for libc++ and dlmalloc
 *   Desktop Kernel Core Component
 **********************************************************/
/*
 * llvm-libc supplies no usable threading for this target -- its pthread types
 * #error on anything that is not Linux, and its portable fallback makes every
 * mutex a no-op. common-include/libc/pthread.h explains that in full. This is
 * the implementation behind the interface declared there.
 *
 * What replaced what: the vendored musl provided these through futexes, which
 * meant thread/__futex.c issuing a real `syscall` instruction. In ring 0 that
 * would have trapped. It never did, because musl's fast paths never reach the
 * futex while libc.threads_minus_1 is 0 -- the whole layer was correct only for
 * as long as nothing contended. These versions block properly instead.
 *
 * Two rules shape everything below:
 *
 *   No allocation, no exceptions, no kernel Objects. Kernel::Semaphore is a
 *   named, refcounted Object built on std::string, so reaching for one here
 *   would make libc++'s static initialisation depend on libc++ being
 *   initialised. Everything is therefore a plain word plus atomic builtins,
 *   which is also what makes the PTHREAD_*_INITIALIZER aggregates valid.
 *
 *   Contended waits yield to the scheduler rather than spin. Sleep(0) sets a
 *   zero-length timer and waits on it, which deschedules the caller and puts it
 *   back on the run queue -- the cheapest real block this kernel has. A pure
 *   spin would livelock a uniprocessor boot, where the thread holding the lock
 *   cannot run until the spinner gives up the CPU.
 */
// muon/kernel.h rather than muon/kernelbase.h: Thread carries a TimerRef, and
// muon/process.h does not include the header that declares one.
#include <muon/kernel.h>
#include <muon/process.h>
#include <pthread.h>

namespace {

// Hand the CPU back while waiting for another thread to make progress.
void Yield() { Desktop::Kernel::Sleep(0); }

unsigned long CurrentThreadId() {
  // Thread::Current() is null before the process manager is up -- static
  // initialisers run in that window and do take locks. Zero is fine as an
  // owner id there: it is single-threaded by construction, so no two callers
  // can disagree about it.
  auto thread = Desktop::Kernel::Thread::Current();
  return thread ? thread->GetId() : 0;
}

} // namespace

extern "C" {

//
// Mutexes
//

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
  unsigned long self = CurrentThreadId();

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
    Yield();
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

//
// Condition variables
//
// A waiter samples __sequence, releases the mutex, and waits for the counter to
// move; a signaller bumps it. There is no wait queue, so a signal wakes every
// waiter and all but one go back around -- a thundering herd that is acceptable
// only because the numbers here are tiny.
//
// In fact nothing in the kernel calls these today. std::condition_variable and
// std::future appear nowhere in kernel/ or drivers/; the symbols are required
// because libc++'s condition_variable.cpp, future.cpp and shared_mutex.cpp are
// in the archive and the kernel is linked --whole-archive. They are implemented
// properly rather than stubbed so that the first real user gets working
// behaviour instead of silent corruption, but a real user is also the point at
// which this should become a proper wait queue on Kernel::Semaphore.
//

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
    Yield();
  }

  __atomic_fetch_sub(&cond->__waiters, 1, __ATOMIC_RELAXED);
  pthread_mutex_lock(mutex);
  return 0;
}

int pthread_cond_timedwait(pthread_cond_t *__restrict cond, pthread_mutex_t *__restrict mutex,
                           const struct timespec *__restrict) {
  // The timeout is ignored: honouring it needs a deadline comparison against a
  // clock this layer does not otherwise depend on, and no caller exists to need
  // it. Waiting longer than asked is at least not a correctness failure for the
  // predicate-loop callers libc++ generates.
  return pthread_cond_wait(cond, mutex);
}

int pthread_cond_signal(pthread_cond_t *cond) {
  __atomic_fetch_add(&cond->__sequence, 1U, __ATOMIC_RELEASE);
  return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond) { return pthread_cond_signal(cond); }

//
// Reader/writer locks
//
// __state is 0 when free, -1 when held for writing, and n when held by n
// readers. Writers are not given priority, so a steady stream of readers can
// starve one; libc++ uses these only for std::shared_mutex, which nothing here
// instantiates.
//

int pthread_rwlock_rdlock(pthread_rwlock_t *lock) {
  for (;;) {
    int state = __atomic_load_n(&lock->__state, __ATOMIC_RELAXED);
    if ((state >= 0) && __atomic_compare_exchange_n(&lock->__state, &state, state + 1, false,
                                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      return 0;
    }

    Yield();
  }
}

int pthread_rwlock_wrlock(pthread_rwlock_t *lock) {
  for (;;) {
    int expected = 0;
    if (__atomic_compare_exchange_n(&lock->__state, &expected, -1, false, __ATOMIC_ACQUIRE,
                                    __ATOMIC_RELAXED)) {
      return 0;
    }

    Yield();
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

//
// One-time initialisation
//
// This is what libc++ drives std::call_once with, and it is the one primitive
// here that genuinely runs during boot.
//

int pthread_once(pthread_once_t *control, void (*routine)(void)) {
  enum { NotRun = 0, Running = 1, Complete = 2 };

  int expected = NotRun;
  if (__atomic_compare_exchange_n(control, &expected, Running, false, __ATOMIC_ACQUIRE,
                                  __ATOMIC_RELAXED)) {
    routine();
    __atomic_store_n(control, Complete, __ATOMIC_RELEASE);
    return 0;
  }

  while (__atomic_load_n(control, __ATOMIC_ACQUIRE) != Complete) {
    Yield();
  }

  return 0;
}

//
// Thread identity and lifetime
//
// pthread_create is deliberately absent. musl never provided it here either --
// its pthread_create.c was not in the old source list -- so nothing has ever
// been able to call it, and libc++'s std::thread constructor is a template that
// is never instantiated. Adding it means deciding how a libc++ thread maps onto
// Kernel::Thread, which is a real design question and not a shim.
//

pthread_t pthread_self(void) { return CurrentThreadId(); }

int pthread_join(pthread_t, void **) { return ENOSYS; }

int pthread_detach(pthread_t) { return ENOSYS; }

//
// Thread-specific storage
//
// This kernel has no TLS runtime at all: no PT_TLS segment, no FS_BASE setup.
// That is the same wall the libc++abi exception globals hit, and the reason
// kernel/runtime/cxa_exception_storage.cpp exists. So "thread-specific" data is
// process-wide here. libc++ uses a key for exactly one thing -- the
// thread_local destructor list behind __cxa_thread_atexit -- and with a single
// kernel-wide value that behaves the way a single-threaded program expects.
//
// If kernel TLS is ever implemented, this and cxa_exception_storage.cpp are the
// two places that have to change together.
//

namespace {

constexpr unsigned MaxKeys = 64;

void *KeyValues[MaxKeys];
void (*KeyDestructors[MaxKeys])(void *);
unsigned NextKey;

} // namespace

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *)) {
  unsigned index = __atomic_fetch_add(&NextKey, 1U, __ATOMIC_RELAXED);
  if (index >= MaxKeys) {
    return EAGAIN;
  }

  KeyValues[index] = nullptr;
  KeyDestructors[index] = destructor;
  *key = index;
  return 0;
}

int pthread_key_delete(pthread_key_t key) {
  if (key >= MaxKeys) {
    return EINVAL;
  }

  KeyValues[key] = nullptr;
  KeyDestructors[key] = nullptr;
  return 0;
}

void *pthread_getspecific(pthread_key_t key) { return (key < MaxKeys) ? KeyValues[key] : nullptr; }

int pthread_setspecific(pthread_key_t key, const void *value) {
  if (key >= MaxKeys) {
    return EINVAL;
  }

  KeyValues[key] = const_cast<void *>(value);
  return 0;
}

} // extern "C"
