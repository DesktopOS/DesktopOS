/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel heap lock
 *   Desktop Kernel Core Component
 **********************************************************/
/*
 * The lock dlmalloc takes around every allocation. It reaches runtime/malloc.c
 * through -DUSE_LOCKS=2 and -include rather than being written into it, so that
 * file stays a verbatim copy of dlmalloc.
 *
 * dlmalloc's own spin locks are not usable here. They are a bare compare and
 * exchange, and this processor can be interrupted into code that allocates
 * while it holds one -- the deferred procedure call queue and the scheduler
 * both do, by way of the containers they push into -- which is a deadlock
 * against itself rather than a race. What the lock below adds is the interrupt
 * protection level, which is how every other lock in the kernel closes that.
 */
#pragma once

#include <stdint.h>

typedef struct {
  uintptr_t value;

  /* The level the holder was at before it took the lock. Inside the lock only
     because there is exactly one holder to read it back: it is written after
     the exchange below succeeds and read before the release, so a processor
     still waiting has not reached it. */
  uint64_t previousIrql;
} HeapLock;

#ifdef __cplusplus
extern "C" {
#endif

/* Zero on success, which is the sense dlmalloc's PREACTION tests. */
int heapLockAcquire(HeapLock *lock);

/* Non-zero on success, which is the opposite sense and dlmalloc's. */
int heapLockTry(HeapLock *lock);

void heapLockRelease(HeapLock *lock);

#ifdef __cplusplus
}
#endif

/* The rest is what dlmalloc asks a user-defined lock for, and only it defines
   USE_LOCKS. The file that implements the three functions above includes this
   header for the type and gets none of it. */
#ifdef USE_LOCKS

#define MLOCK_T HeapLock
#define INITIAL_LOCK(lk) ((lk)->value = 0, (lk)->previousIrql = 0, 0)
#define DESTROY_LOCK(lk) (0)
#define ACQUIRE_LOCK(lk) heapLockAcquire(lk)
#define TRY_LOCK(lk) heapLockTry(lk)
#define RELEASE_LOCK(lk) heapLockRelease(lk)

static HeapLock malloc_global_mutex = {0, 0};

#endif
