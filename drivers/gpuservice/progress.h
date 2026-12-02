/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU context timelines
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstdint>
#include <functional>
#include <gpu/progress.h>

namespace desktop::gpuservice {

// A context's timelines, below DESKTOP_GPU_MAX_TIMELINES: the sequences issued and finished on
// each, and its progress page, where the driver reports their completion as <gpu/progress.h>
// describes and which the client maps read-only. Timeline zero is work the driver finishes before
// answering.
//
// A submission has finished once it has completed, or once the ring it was on has been restarted
// without completing it, as after a reset: the GPU will not run it, so its memory can go, though
// the progress page never reports it complete.
class Progress {
public:
  using Sequences = std::array<uint32_t, DESKTOP_GPU_MAX_TIMELINES>;

  Progress() = default;
  Progress(const Progress &) = delete;
  Progress &operator=(const Progress &) = delete;

  // Allocates the progress page, zeroed. False, with `reason` set, if there is no memory for it.
  bool allocatePage(const char *&reason);

  // The next sequence on `timeline`, below DESKTOP_GPU_MAX_TIMELINES. Sequences start at 1.
  uint32_t nextSequence(uint32_t timeline) { return ++issued_[timeline]; }

  // The last sequence issued on `timeline`, or zero.
  uint32_t issued(uint32_t timeline) const { return issued_[timeline]; }

  // The last sequence issued on each timeline.
  const Sequences &issued() const { return issued_; }

  // Records that `sequence` has completed on `timeline` and wakes waiters, as <gpu/progress.h>
  // describes. An earlier sequence than the page holds is ignored.
  void complete(uint32_t timeline, uint32_t sequence);

  // Records that `sequence` on `timeline` will never run, since its ring was restarted without
  // completing it. It counts as finished, and the progress page is left alone.
  void abandon(uint32_t timeline, uint32_t sequence);

  // The last sequence on `timeline` that has finished: completed or abandoned.
  uint32_t finished(uint32_t timeline) const { return finished_[timeline]; }

  // Whether every submission in `issued` has finished, on every timeline but zero.
  bool finished(const Sequences &issued) const;

  // Marks the context lost, as <gpu/progress.h> describes, and tells whoever onLost names.
  void lose();

  // Called by lose(), so the client's other ways of learning of it say so too, whichever part of
  // the driver lost the context.
  void onLost(std::function<void()> lost) { whenLost_ = std::move(lost); }

  // The progress page as the driver reads it, and its pages, which the client maps read-only.
  const desktop_gpu_progress &page() const { return *progress_; }
  const base::Pageset &pages() const { return progressPages_; }

private:
  void finish(uint32_t timeline, uint32_t sequence);

  Sequences issued_{};
  Sequences finished_{};
  std::function<void()> whenLost_;
  base::Pageset progressPages_;
  base::Vmar progressMapping_;
  desktop_gpu_progress *progress_ = nullptr;
};
} // namespace desktop::gpuservice
