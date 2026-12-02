/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU context timelines
 *   Desktop Drivers
 **********************************************************/
#include "progress.h"

#include <base/process.h>
#include <base/system/futex.h>
#include <cstring>
#include <exception>
#include <limits>

namespace desktop::gpuservice {

bool Progress::allocatePage(const char *&reason) {
  try {
    constexpr size_t kPage = 4096;
    progressPages_ = base::PagesetRef::create(kPage);
    progressPages_.alloc(0, kPage);
    progressMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kPage);
    progress_ = reinterpret_cast<desktop_gpu_progress *>(
        progressMapping_.map(progressPages_, kPage, MemoryPermissions::kReadWrite,
                             MemoryCache::kWriteBack, 0, progressMapping_.start()));
    memset(progress_, 0, kPage);
  } catch (const std::exception &) {
    reason = "there is no memory for its progress page";
    return false;
  }
  return true;
}

bool Progress::finished(const Sequences &issued) const {
  // Timeline zero is work the driver finished before answering.
  for (size_t timeline = 1; timeline < issued.size(); ++timeline) {
    if (static_cast<int32_t>(finished_[timeline] - issued[timeline]) < 0) {
      return false;
    }
  }
  return true;
}

void Progress::finish(uint32_t timeline, uint32_t sequence) {
  if (static_cast<int32_t>(sequence - finished_[timeline]) > 0) {
    finished_[timeline] = sequence;
  }
}

void Progress::complete(uint32_t timeline, uint32_t sequence) {
  finish(timeline, sequence);
  auto *completed = &progress_->completed[timeline];
  if (static_cast<int32_t>(sequence - __atomic_load_n(completed, __ATOMIC_RELAXED)) > 0) {
    __atomic_store_n(completed, sequence, __ATOMIC_RELEASE);
  }
  __atomic_fetch_add(&progress_->generation, 1u, __ATOMIC_RELEASE);
  base::futexWake(reinterpret_cast<int *>(&progress_->generation),
                  std::numeric_limits<size_t>::max());
}

void Progress::abandon(uint32_t timeline, uint32_t sequence) { finish(timeline, sequence); }

void Progress::lose() {
  __atomic_store_n(&progress_->lost, 1u, __ATOMIC_RELEASE);
  __atomic_fetch_add(&progress_->generation, 1u, __ATOMIC_RELEASE);
  base::futexWake(reinterpret_cast<int *>(&progress_->generation),
                  std::numeric_limits<size_t>::max());
  if (whenLost_) {
    whenLost_();
  }
}
} // namespace desktop::gpuservice
