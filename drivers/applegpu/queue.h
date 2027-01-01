/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Queues of an Apple GPU
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "jobs.h"
#include "memory.h"
#include "mmu.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::apple_gpu {
class Gpu;
class WorkQueue;

// How a submission ended.
enum class Outcome {
  kDone,
  kKilled, // by what another's work did
  kFault,
  kTimeout,
  kLost, // with the GPU
};

// An address space that is in the GPU's table for as long as this is.
class Entered {
public:
  Entered(Mmu &mmu, AddressSpace &space, uint32_t slot) : mmu_(mmu), space_(space), slot_(slot) {}
  ~Entered() { mmu_.leave(space_); }
  Entered(const Entered &) = delete;
  Entered &operator=(const Entered &) = delete;
  uint32_t slot() const { return slot_; }

private:
  Mmu &mmu_;
  AddressSpace &space_;
  uint32_t slot_;
};

// What a client submitted at once. Each of its jobs holds it, and `finished` is called as the last
// of them ends.
struct Submission {
  std::shared_ptr<Entered> space;
  uint32_t unfinished = 0;
  Outcome outcome = Outcome::kDone;
  std::function<void(Outcome)> finished;
};

// An entry of a queue, and what the firmware and the GPU use as they carry it out.
struct Work {
  Block object;
  std::vector<Block> more;
  std::vector<std::shared_ptr<void>> kept;
  std::shared_ptr<Submission> submission; // none for what is not a job
  uint32_t value = 0;                     // what the queue's stamp is once it is done
};

// The stamps by which queues say how far they are, one for each queue with work: the GPU counts one
// up as a job ends. Another queue can wait for one to reach a value.
class Stamps {
public:
  static constexpr uint32_t kStep = 0x100;

  Stamps(Heap &shared, Heap &own);

  // A stamp for `owner`, or nothing if all are taken. It goes on from where it was left.
  std::optional<uint32_t> take(WorkQueue &owner);
  void give(uint32_t slot) { owners_[slot] = nullptr; }
  WorkQueue *owner(uint32_t slot) const {
    return (slot < firmware::kEventSlots) ? owners_[slot] : nullptr;
  }

  uint32_t value(uint32_t slot) const {
    return load(stamps_.as<uint32_t>(slot * sizeof(uint32_t)));
  }
  uint64_t address(uint32_t slot) const { return stamps_.address() + slot * sizeof(uint32_t); }
  uint64_t firmwareAddress(uint32_t slot) const {
    return firmwareStamps_.address() + slot * sizeof(uint32_t);
  }

private:
  Block stamps_;
  Block firmwareStamps_;
  WorkQueue *owners_[firmware::kEventSlots]{};
};

// A point in a queue's work: its stamp having reached a value.
struct Point {
  uint64_t stamp = 0;
  uint64_t firmwareStamp = 0;
  uint32_t slot = 0;
  uint32_t value = 0;
};

// A queue of one kind of job, which the firmware runs one after the other.
class WorkQueue {
public:
  // `context` and `notifiers` are the addresses of the client's GpuContext and NotifierList.
  // `priority` is from zero, the highest.
  WorkQueue(Gpu &gpu, firmware::Pipe pipe, uint32_t priority, uint32_t number, uint64_t context,
            uint64_t notifiers);
  ~WorkQueue();
  WorkQueue(const WorkQueue &) = delete;
  WorkQueue &operator=(const WorkQueue &) = delete;

  firmware::Pipe pipe() const { return pipe_; }
  uint64_t address() const { return info_.address(); }

  // Whether `entries`, of which `jobs` are jobs, fit, and it has a stamp to count them with, which
  // it takes if it can.
  bool ready(size_t entries, size_t jobs);

  // Lets the stamp go again if there is nothing to count with it.
  void relax();

  // How far it is once everything so far is done. Only while it is ready or has work.
  Point last() const;
  // last(), or nothing if everything is done.
  std::optional<Point> unfinished() const {
    return pending_.empty() ? std::nullopt : std::optional(last());
  }
  uint64_t jobs() const { return jobs_; }

  // Adds work, whose values follow last()'s, and has the firmware run it.
  void run(std::vector<Work> work);

  // Ends the work whose stamp has been reached.
  void advance();

  // Says how the jobs up to `value` end, which the firmware has yet to do, unless they have ended.
  void spoil(uint32_t value, const std::function<Outcome(const Work &)> &outcome);

  // Ends everything, since the GPU will not.
  void abandon(Outcome outcome);

  bool idle() const { return pending_.empty(); }

private:
  static constexpr uint32_t kEntries = 0x500;
  static constexpr size_t kMostJobs = 127;

  void finish(size_t count);

  Gpu &gpu_;
  firmware::Pipe pipe_;
  uint32_t priority_;
  Block ring_;
  Block entries_;
  Block scratch_;
  Block info_;
  bool known_ = false; // to the firmware
  uint32_t writeAt_ = 0;
  std::deque<Work> pending_;
  size_t pendingJobs_ = 0;
  std::optional<uint32_t> stamp_;
  uint32_t value_ = 0;
  uint64_t jobs_ = 0;
};

// Jobs that go on a queue together.
class Batch {
public:
  explicit Batch(WorkQueue &queue) : queue_(queue), last_(queue.last()), jobs_(queue.jobs()) {}

  WorkQueue &queue() const { return queue_; }

  // How far the queue is before the next job, and after.
  const Point &last() const { return last_; }
  Point next() const {
    auto point = last_;
    point.value += Stamps::kStep;
    return point;
  }

  // The next job's number.
  uint64_t number() const { return jobs_; }

  // Adds something to be done before the next job, and the next job.
  void prepare(Block object, std::vector<std::shared_ptr<void>> kept = {});
  void add(Work job);

  size_t size() const { return work_.size(); }
  void run() {
    if (!work_.empty()) {
      queue_.run(std::move(work_));
    }
  }

private:
  WorkQueue &queue_;
  Point last_;
  uint64_t jobs_;
  std::vector<Work> work_;
};

// Has `batch`'s queue wait for `point` before its next job. `within` if the two are halves of one
// job.
void wait(Gpu &gpu, Batch &batch, const Point &point, bool within);

// The steps of a job, in a row.
class Steps {
public:
  // Returns where it is from the start.
  template <typename Step> size_t add(const Step &step) {
    auto at = bytes_.size();
    const auto *from = reinterpret_cast<const uint8_t *>(&step);
    bytes_.insert(bytes_.end(), from, from + sizeof(Step));
    return at;
  }
  size_t size() const { return bytes_.size(); }
  Block build(Heap &heap) const;

private:
  std::vector<uint8_t> bytes_;
};
} // namespace desktop::apple_gpu
