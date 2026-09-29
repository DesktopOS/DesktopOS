/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* Mesa's futex over DesktopOS's: what simple_mtx and util_queue fences wait and wake with. */

#include <base/system/futex.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <time.h>

#include "util/futex.h"

/* Wakes `count` waiters; Mesa asks for one or for every waiter (INT32_MAX). */
int futex_wake(uint32_t *addr, int32_t count) {
  auto status = desktop::base::futexWake(
      reinterpret_cast<int *>(addr), (count == INT32_MAX) ? SIZE_MAX : static_cast<size_t>(count));
  if (status != desktop::SystemCallError::kSuccess) {
    errno = EINVAL;
    return -1;
  }
  return 0;
}

/* Waits while the word holds `value`, until `timeout`, an absolute CLOCK_MONOTONIC time, if there
 * is one. Answers as Linux's FUTEX_WAIT_BITSET does: 0 after a wake, which may be spurious, and -1
 * with errno EAGAIN when the word already differs or ETIMEDOUT when the time passes. */
int futex_wait(uint32_t *addr, int32_t value, const struct timespec *timeout) {
  int64_t micros = -1;
  if (timeout) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t left = (static_cast<int64_t>(timeout->tv_sec) - now.tv_sec) * 1000000000 +
                   (timeout->tv_nsec - now.tv_nsec);
    if (left <= 0) {
      errno = ETIMEDOUT;
      return -1;
    }
    /* Rounded up, so a wait shorter than a microsecond still waits. */
    micros = (left + 999) / 1000;
  }

  auto status = desktop::base::futexWait(reinterpret_cast<int *>(addr), value, micros);
  switch (status) {
  case desktop::SystemCallError::kSuccess:
    return 0;
  case desktop::SystemCallError::kNotReady:
    errno = EAGAIN;
    return -1;
  case desktop::SystemCallError::kTimedOut:
    errno = ETIMEDOUT;
    return -1;
  default:
    errno = EINVAL;
    return -1;
  }
}
