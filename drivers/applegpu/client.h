/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What an Apple GPU does for a client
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
#include "queue.h"
#include "tiler.h"

#include <array>
#include <base/async.h>
#include <base/process.h>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>
// clang-format off
#include <drm-uapi/asahi_drm.h>
// clang-format on

namespace desktop::apple_gpu {
class Gpu;

// A client's address space: what it mapped, and a part that is the driver's for what its jobs need.
class ClientSpace : public std::enable_shared_from_this<ClientSpace> {
public:
  // The least the driver's part may be.
  static constexpr uint64_t kLeastOwn = 0x20000000;

  // The driver's part is [start, end), whole pages within the client's range. Its memory is charged
  // to `payer`. Throws for want of memory.
  ClientSpace(Gpu &gpu, uint64_t start, uint64_t end, std::shared_ptr<const base::Process> payer);
  ~ClientSpace();

  // Maps whole pages of `memory` from `offset`, or the one page there over and over if `onePage`,
  // in place of what was in the range. False if the range is not the client's or there is no
  // memory.
  bool map(uint64_t address, uint64_t size, std::shared_ptr<Buffer> memory, uint64_t offset,
           Protection protection, bool onePage);
  bool unmap(uint64_t address, uint64_t size);
  void unmap(const Buffer &memory);

  // Keeps it in the GPU's table, or nothing if that is full of others with work.
  std::shared_ptr<Entered> enter();

  // For the GPU alone, and for its firmware as well.
  Heap &gpuHeap() { return gpuHeap_; }
  Heap &sharedHeap() { return sharedHeap_; }

private:
  struct Mapping {
    uint64_t size = 0;
    uint64_t offset = 0;
    std::shared_ptr<Buffer> memory;
  };

  bool allowed(uint64_t address, uint64_t size) const;
  void clear(uint64_t address, uint64_t size);

  Gpu &gpu_;
  uint64_t start_;
  uint64_t end_;
  Buffer page_;
  AddressSpace space_;
  Heap gpuHeap_;
  Heap sharedHeap_;
  std::map<uint64_t, Mapping> mappings_; // by where they start
};

// Memory of a client's the firmware writes times into.
class TimeBuffer {
public:
  // Throws for want of memory or addresses. Whole pages of `memory`.
  TimeBuffer(Gpu &gpu, std::shared_ptr<Buffer> memory, uint64_t offset, uint64_t size);
  ~TimeBuffer();
  TimeBuffer(const TimeBuffer &) = delete;
  TimeBuffer &operator=(const TimeBuffer &) = delete;
  uint64_t address() const { return address_; }
  uint64_t size() const { return size_; }

private:
  Gpu &gpu_;
  std::shared_ptr<Buffer> memory_;
  uint64_t address_ = 0;
  uint64_t size_;
};
using TimeBuffers = std::map<uint32_t, std::shared_ptr<TimeBuffer>>;

// What a client submits its jobs to: a queue of each kind the firmware has, and the tiler's buffer.
class Queue {
public:
  // The most jobs in one submission.
  static constexpr uint32_t kMostJobs = 64;

  // `priority` is from zero, the highest. `shaders` is what the addresses of shaders are from.
  Queue(Gpu &gpu, std::shared_ptr<ClientSpace> space, uint32_t priority, uint64_t shaders);
  Queue(const Queue &) = delete;
  Queue &operator=(const Queue &) = delete;

  // Runs commands as drm_asahi_submit has them, once there is room, and then calls `finished`.
  // Zero, or a negative errno with nothing run: -EINVAL for what is not well formed, and -EIO if
  // the GPU is lost.
  base::Async<int> submit(std::span<const uint8_t> commands, const TimeBuffers &times,
                          std::function<void(Outcome)> finished);

  // Waits for everything submitted to end, and has the firmware forget the queue, which then may
  // go.
  base::Async<bool> close();

private:
  struct Submitting;
  struct Times;

  static int check(std::span<const uint8_t> commands, const TimeBuffers &times, size_t &renders,
                   size_t &computes);
  static std::optional<Tiling> tile(const drm_asahi_cmd_render &render, uint32_t clusters);
  bool ready(size_t renders, size_t computes);
  void build(std::span<const uint8_t> commands, Submitting &submitting);
  void render(const drm_asahi_cmd_render &render, Submitting &submitting, bool last);
  void compute(const drm_asahi_cmd_compute &compute, Submitting &submitting, bool last);

  Gpu &gpu_;
  std::shared_ptr<ClientSpace> space_;
  uint64_t shaders_;
  uint32_t number_;
  Block context_;
  Block notifiers_;
  Block threshold_;
  Block notifier_;
  TilerMemory tiler_;
  std::array<WorkQueue, firmware::kPipes> queues_; // by firmware::Pipe
  uint64_t counter_ = 0;
};
} // namespace desktop::apple_gpu
