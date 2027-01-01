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
#include "queue.h"

#include "gpu.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace desktop::apple_gpu {
namespace {
// Scratch memory of the firmware's for each queue.
constexpr size_t kScratch = 0x2c18;

// Stamps count in 32 bits and wrap.
bool reached(uint32_t stamp, uint32_t value) { return static_cast<int32_t>(stamp - value) >= 0; }
} // namespace

// Each starts apart from the others, so that a value of one is not taken for another's.
Stamps::Stamps(Heap &shared, Heap &own)
    : stamps_(shared.allocate(firmware::kEventSlots * sizeof(uint32_t))),
      firmwareStamps_(own.allocate(firmware::kEventSlots * sizeof(uint32_t))) {
  for (uint32_t slot = 0; slot < firmware::kEventSlots; ++slot) {
    stamps_.as<uint32_t>(slot * sizeof(uint32_t)) = slot << 24;
  }
}

std::optional<uint32_t> Stamps::take(WorkQueue &owner) {
  for (uint32_t slot = 0; slot < firmware::kEventSlots; ++slot) {
    if (!owners_[slot]) {
      owners_[slot] = &owner;
      return slot;
    }
  }
  return std::nullopt;
}

WorkQueue::WorkQueue(Gpu &gpu, firmware::Pipe pipe, uint32_t priority, uint32_t number,
                     uint64_t context, uint64_t notifiers)
    : gpu_(gpu), pipe_(pipe), priority_(priority),
      ring_(gpu.heaps().shared.allocate(sizeof(firmware::QueueRing))),
      entries_(gpu.heaps().shared.allocate(kEntries * sizeof(uint64_t))),
      scratch_(gpu.heaps().own.allocate(kScratch)),
      info_(gpu.heaps().own.allocate(sizeof(firmware::QueueInfo))) {
  ring_.as<firmware::QueueRing>().ringSize = kEntries;
  auto &info = info_.as<firmware::QueueInfo>();
  info.state = ring_.address();
  info.ring = entries_.address();
  info.notifierList = notifiers;
  info.gpuBuffer = scratch_.address();
  info.eventId = -1;
  info.priority = firmware::kPriorityOf[priority];
  if (pipe == firmware::Pipe::kCompute) {
    info.priority.f0 = 0;
    info.priority.f5 = 1;
  }
  info.unknown4C = -1;
  info.number = number;
  info.unknown54 = -1;
  info.gpuContext = context;
}

WorkQueue::~WorkQueue() {
  if (stamp_) {
    gpu_.stamps().give(*stamp_);
  }
}

void WorkQueue::relax() {
  if (pending_.empty() && stamp_) {
    gpu_.stamps().give(*stamp_);
    stamp_.reset();
  }
}

bool WorkQueue::ready(size_t entries, size_t jobs) {
  if ((pending_.size() + entries >= kEntries) || (pendingJobs_ + jobs > kMostJobs)) {
    return false;
  }
  if (!stamp_) {
    stamp_ = gpu_.stamps().take(*this);
    if (!stamp_) {
      return false;
    }
    value_ = gpu_.stamps().value(*stamp_);
  }
  return true;
}

Point WorkQueue::last() const {
  const auto &stamps = gpu_.stamps();
  return {.stamp = stamps.address(*stamp_),
          .firmwareStamp = stamps.firmwareAddress(*stamp_),
          .slot = *stamp_,
          .value = value_};
}

void WorkQueue::run(std::vector<Work> work) {
  auto *entries = reinterpret_cast<uint64_t *>(entries_.bytes());
  for (auto &entry : work) {
    store(entries[writeAt_], entry.object.address());
    writeAt_ = (writeAt_ + 1) % kEntries;
    value_ = entry.submission ? entry.value : value_;
    if (entry.submission) {
      ++entry.submission->unfinished;
      ++pendingJobs_;
      ++jobs_;
    }
    pending_.push_back(std::move(entry));
  }
  sync();
  store(ring_.as<firmware::QueueRing>().cpuWriteAt, writeAt_);
  sync();
  gpu_.run(priority_, {.pipe = pipe_,
                       .queue = info_.address(),
                       .writeAt = writeAt_,
                       .eventSlot = *stamp_,
                       .isNew = !known_,
                       .reserved = {}});
  known_ = true;
}

void WorkQueue::advance() {
  if (!stamp_) {
    return;
  }
  auto stamp = gpu_.stamps().value(*stamp_);
  size_t done = 0;
  while ((done < pending_.size()) && reached(stamp, pending_[done].value)) {
    ++done;
  }
  finish(done);
}

// The stamp goes back with the last of the work, before anyone is told of it.
void WorkQueue::finish(size_t count) {
  std::vector<Work> done;
  done.reserve(count);
  for (; count; --count) {
    done.push_back(std::move(pending_.front()));
    pending_.pop_front();
    pendingJobs_ -= done.back().submission ? 1 : 0;
  }
  relax();
  for (auto &work : done) {
    if (auto submission = std::exchange(work.submission, nullptr);
        submission && !--submission->unfinished) {
      submission->space.reset();
      submission->finished(submission->outcome);
    }
  }
}

void WorkQueue::spoil(uint32_t value, const std::function<Outcome(const Work &)> &outcome) {
  advance();
  for (auto &work : pending_) {
    if (!reached(value, work.value)) {
      break;
    }
    if (work.submission && (work.submission->outcome == Outcome::kDone)) {
      work.submission->outcome = outcome(work);
    }
  }
}

void WorkQueue::abandon(Outcome outcome) {
  advance();
  for (auto &work : pending_) {
    if (work.submission) {
      work.submission->outcome = outcome;
    }
  }
  finish(pending_.size());
}

void Batch::prepare(Block object, std::vector<std::shared_ptr<void>> kept) {
  work_.push_back({.object = std::move(object),
                   .more = {},
                   .kept = std::move(kept),
                   .submission = {},
                   .value = next().value});
}

void Batch::add(Work job) {
  last_ = next();
  ++jobs_;
  job.value = last_.value;
  work_.push_back(std::move(job));
}

void wait(Gpu &gpu, Batch &batch, const Point &point, bool within) {
  auto block = gpu.heaps().own.allocate(sizeof(firmware::Barrier));
  block.as<firmware::Barrier>() = {.tag = firmware::Command::kBarrier,
                                   .waitStamp = point.firmwareStamp,
                                   .waitValue = point.value,
                                   .waitSlot = point.slot,
                                   .stampSelf = batch.next().value,
                                   .number = within ? 0 : 0xffffbbbb,
                                   .externalBarrier = 0,
                                   .internalBarrierType = within ? 0u : 1u,
                                   .reserved0 = {}};
  batch.prepare(std::move(block));
}

Block Steps::build(Heap &heap) const {
  auto block = heap.allocate(bytes_.size());
  std::memcpy(block.bytes(), bytes_.data(), bytes_.size());
  return block;
}
} // namespace desktop::apple_gpu
