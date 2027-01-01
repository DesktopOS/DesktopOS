/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A submission to an Apple GPU as it is put together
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
#include "client.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::apple_gpu {
// Where a job's times go, if anyone asked.
struct Queue::Times {
  firmware::TimestampPointers addresses{};
  std::vector<std::shared_ptr<void>> kept;
  explicit operator bool() const { return addresses.startAddress || addresses.endAddress; }

  Times(const drm_asahi_timestamps &asked, const TimeBuffers &buffers) {
    addresses.startAddress = find(asked.start, buffers);
    addresses.endAddress = find(asked.end, buffers);
  }

private:
  uint64_t find(const drm_asahi_timestamp &time, const TimeBuffers &buffers) {
    if (!time.handle) {
      return 0;
    }
    const auto &buffer = buffers.at(time.handle);
    kept.push_back(buffer);
    return buffer->address() + time.offset;
  }
};

// The jobs of one submission, before any of them runs.
struct Queue::Submitting {
  std::shared_ptr<Submission> submission;
  const TimeBuffers &times;
  std::optional<Batch> vertex;
  std::optional<Batch> fragment;
  std::optional<Batch> compute;
  firmware::Attachments vertexAttachments{};
  firmware::Attachments fragmentAttachments{};
  firmware::Attachments computeAttachments{};
};

// What ends each job: its stamps.
inline firmware::JobMeta jobMeta(const Batch &batch, bool flush) {
  auto point = batch.next();
  return {.unknown0 = 0,
          .unknown2 = 0,
          .noPreemption = 0,
          .stamp = point.stamp,
          .firmwareStamp = point.firmwareStamp,
          .stampValue = point.value,
          .stampSlot = point.slot,
          .notifierIndex = 0,
          .flushStamps = flush,
          .number = 0,
          .eventSequence = static_cast<uint32_t>(batch.number())};
}

inline firmware::EncoderParameters encoderParameters(uint64_t samplers, uint32_t count) {
  return {.unknown8 = 0,
          .syncGrow = 0,
          .unknown10 = 0,
          .encoderId = 0,
          .unknown18 = 0,
          .unknownMask = 0xffffffff,
          .samplerArray = samplers,
          .samplerCount = count,
          .samplerMax = count + 1};
}

// The steps between the start of the job at `address` and its end: waiting for the GPU to do it,
// with the times taken around that if they are wanted. `unknownTime` is where one of the job's
// fields is.
template <typename Job>
void waitAndTime(Steps &steps, uint64_t address, uint32_t waitStep, uint64_t queue,
                 uint64_t unknownTime, bool timed) {
  firmware::TakeTime time{.header = firmware::step::kTakeStartTime,
                          .commandTime = address + offsetof(Job, commandTime),
                          .timePointers = address + offsetof(Job, timestampPointers),
                          .updateTime = address + offsetof(Job, timestampPointers.startAddress),
                          .workQueue = queue,
                          .userTimePointers = address + offsetof(Job, userTimestampPointers),
                          .unknownTime = unknownTime,
                          .number = 0,
                          .unknown30Padding = 0};
  if (timed) {
    steps.add(time);
  }
  steps.add(waitStep);
  if (timed) {
    time.header = firmware::step::kTakeEndTime;
    time.updateTime = address + offsetof(Job, timestampPointers.endAddress);
    steps.add(time);
  }
}

// How far back a job's last step has to go to start it again.
inline int32_t backTo(size_t start, const Steps &steps) {
  return static_cast<int32_t>(start) - static_cast<int32_t>(steps.size());
}
} // namespace desktop::apple_gpu
