/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU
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
#include "../rtkit/coprocessor.h"
#include "channel.h"
#include "firmware.h"
#include "memory.h"
#include "mmu.h"
#include "queue.h"
#include "tiler.h"

#include <array>
#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::apple_gpu {
// What a GPU is, by its own registers.
struct Identity {
  uint32_t version = 0;
  uint32_t generation = 0; // 13 for an M1's
  uint32_t revision = 0;   // 0x21 for C1
  uint32_t clusters = 0;
  uint32_t coresPerCluster = 0;
  uint32_t geometryPipes = 0;         // in a cluster
  std::array<uint32_t, 2> coreMask{}; // a bit for each core, cluster after cluster
  uint32_t cores = 0;                 // the ones that work

  uint32_t clusterMask(uint32_t cluster) const {
    auto at = cluster * coresPerCluster;
    return (coreMask[at / 32] >> (at % 32)) & ((1u << coresPerCluster) - 1);
  }
};

// Why the GPU could not reach an address.
struct Fault {
  uint64_t address = 0;
  uint32_t slot = 0;
  uint32_t unit = 0;
  uint32_t reason = 0;
  bool read = false;
  std::string describe() const;
};

// Where the driver keeps what it shares with the firmware, in the half of the address space that is
// every one's.
struct Heaps {
  Heaps(base::DeviceRef device, AddressSpace &space);

  // The firmware's alone, which it caches, and what the GPU reads as well.
  Heap own;
  Heap gpuRead;
  // What the driver looks at while the firmware writes it, and the other way around.
  Heap shared;
  Heap sharedRead;
  // What every coprocessor asks for.
  Heap logs;
};

// The GPU of an M1 Pro, through its firmware, which is a coprocessor's. Everything runs on the
// executor's thread. It is made once for a device and never destroyed, since the firmware goes on
// using what it was given. See drivers/applegpu/README.md.
class Gpu {
public:
  // What the boot loader prepared, and the device's own registers.
  struct Parts {
    std::string name;
    drivers::Registers processor;
    drivers::Registers registers;
    Mmu::Regions regions;
    std::vector<uint8_t> powerTable;
    std::vector<uint8_t> machineTable;
    std::vector<uint8_t> globals;
  };

  Gpu(base::Executor &executor, base::DeviceRef device, Parts parts, drivers::Companion mailbox);
  ~Gpu();

  // Starts the firmware, once the GPU has power. False for the reason failure() gives.
  base::Async<bool> start();
  const std::string &failure() const { return failure_; }
  const Identity &identity() const { return identity_; }
  // Whether a shader that reads where nothing is mapped goes on.
  bool softFaults() const;

  // Called once if the firmware is lost, after which it does nothing more and every submission has
  // ended.
  void onFailure(std::function<void()> failed) { failed_ = std::move(failed); }
  bool working() const { return started_ && failure_.empty(); }

  // For the queues. Every one of these is for a GPU that has started.
  base::DeviceRef device() const { return device_; }
  Mmu &mmu() { return *mmu_; }
  Heaps &heaps() { return *heaps_; }
  Stamps &stamps() { return *stamps_; }
  TilerSlots &tilerSlots() { return tilerSlots_; }
  Ranges &timeRanges() { return timeRanges_; }
  uint32_t nextQueue() { return ++queues_; }
  // Where the firmware counts what it does of a kind of job.
  uint64_t statistics(firmware::Pipe pipe) const;

  // Whether the firmware's channels have room for a submission.
  bool ready() const;
  // Has the firmware run what was put on a queue.
  void run(uint32_t priority, const firmware::RunQueue &message);
  // A submission starts, and ends: the firmware does not turn the GPU off in between.
  void begin();
  void end();

  // Waits for work to end, or for room in a channel. False if the GPU is lost.
  base::Async<bool> untilChanged();

  // Has the firmware drop what it has cached, now and then, so that the memory of ended jobs can be
  // used again. Nothing waits for it unless much is set aside. False if the GPU is lost.
  base::Async<bool> tidy();

  // Has the firmware forget a queue's context, and drop what it has cached.
  base::Async<bool> forget(const Block &context);

private:
  struct Channels;

  rtkit::Host host();
  bool identify();
  void fail(std::string why);
  Block table(const std::vector<uint8_t> &from);
  void mapRegisters(firmware::MachineTable &table);
  void prepare();

  // Asks the firmware for something, and waits for it to have taken what was asked. False if it
  // does not in time.
  base::Async<bool> ask(const firmware::ControlMessage &message);
  base::Async<bool> until(std::function<bool()> reached);
  void ring(uint64_t which);

  void received(uint64_t message);
  void readLog();
  void readEvents();
  std::optional<Fault> fault() const;

  base::Async<bool> flush(firmware::ControlMessage message);
  base::Task flushLater();
  // Ends what the GPU was doing as it stopped, by the stamps the firmware wrote down: what the
  // fault was of, if it says, and otherwise what `slot` counts, with `outcome`, and the rest
  // killed.
  void stopped(std::optional<uint32_t> slot, Outcome outcome);
  base::Task resume();
  base::Task recover(firmware::Pipe pipe, uint64_t queue, uint32_t value);
  void grow(uint32_t spaceSlot, uint32_t bufferSlot, uint32_t counter);

  base::Executor &executor_;
  base::DeviceRef device_;
  Parts parts_;
  Identity identity_;
  std::string failure_;
  std::function<void()> failed_;
  rtkit::Coprocessor coprocessor_;
  std::unique_ptr<Mmu> mmu_;
  std::unique_ptr<Heaps> heaps_;
  std::unique_ptr<Channels> channels_;
  std::unique_ptr<Stamps> stamps_;
  TilerSlots tilerSlots_;
  Ranges timeRanges_;
  uint32_t queues_ = 0;
  bool started_ = false;
  base::Waiters changed_{executor_};
  base::AsyncMutex flushing_{executor_};
  bool flushAsked_ = false;

  // The firmware's start and everything it leads to.
  std::vector<Block> kept_;
  Block runtime_;
  Block globals_;
  Block status_;
  Block start_;
  std::unique_ptr<Buffer> bufferControl_;
};
} // namespace desktop::apple_gpu
