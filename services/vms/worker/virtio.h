/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio devices on the guest's memory bus
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "memory.h"
#include "state.h"
#include <chrono>
#include <functional>
#include <mutex>
#include <stddef.h>
#include <stdint.h>
#include <vector>

// The device side of virtio over MMIO, version 2, with split queues: the registers, the queues,
// and what each device does. library/virtio is the driver side, for a host's devices. Everything
// here runs under the machine's lock, and every address the guest gives is checked through
// Memory::at.
namespace desktop::vms::worker::virtio {

inline constexpr uint64_t kVersion1 = uint64_t{1} << 32;

// A chain may be one descriptor naming a table of its own. Every queue takes them; a device whose
// requests are long offers them.
inline constexpr uint64_t kIndirect = uint64_t{1} << 28;

// How long Device::settle waits.
inline constexpr auto kSettleWait = std::chrono::seconds(5);

// Device types.
inline constexpr uint32_t kConsole = 3;
inline constexpr uint32_t kEntropy = 4;
inline constexpr uint32_t kBalloon = 5;
inline constexpr uint32_t kSockets = 19;
inline constexpr uint32_t kPersistentMemory = 27;

// One buffer of a chain, in this process.
struct Buffer {
  uint8_t *data;
  uint32_t size;
};

// A chain of buffers the driver made available: those the device reads, then those it writes.
struct Chain {
  uint16_t head = 0;
  std::vector<Buffer> readable;
  std::vector<Buffer> writable;

  size_t readableSize() const;
  size_t writableSize() const;

  // Copies the readable bytes from `offset`, as many as there are up to `size`, and says how many.
  size_t read(size_t offset, void *to, size_t size) const;

  // Writes into the writable buffers from `offset`, as much as fits, and says how much.
  size_t write(size_t offset, const void *from, size_t size);
};

class Queue {
public:
  static constexpr uint16_t kMostSize = 256;

  void reset();

  // Takes at most `buffers` buffers, fewer than kMostSize.
  void limit(uint16_t buffers);

  // Takes the next chain the driver made available. False when there is none, or when the queue
  // is broken: a chain that names memory the guest does not have, or loops, breaks it for good.
  bool take(const Memory &memory, Chain &chain);

  // Hands a chain back, with how many bytes were written into it.
  void give(const Memory &memory, uint16_t head, uint32_t written);

  // Whether the driver wants an interrupt for buffers handed back.
  bool interrupts(const Memory &memory) const;

  bool usable() const { return ready && !broken; }

  // The queue in a saved guest (state.h).
  void save(Saved &saved) const;
  bool load(Loaded &loaded);

  // The most buffers the device takes, which the driver may lower.
  uint16_t most = kMostSize;

  // As the driver set it.
  uint16_t size = kMostSize;
  bool ready = false;
  uint64_t descriptors = 0;
  uint64_t driver = 0;
  uint64_t device = 0;

  bool broken = false;

private:
  bool fail(const char *why);

  // Adds the buffers of a chain of descriptors, from the one at `index` of the `count` in `table`,
  // and says why it could not, or null.
  static const char *follow(const Memory &memory, const uint8_t *table, uint32_t count,
                            uint32_t index, Chain &chain, bool nested);

  uint16_t nextAvailable_ = 0;
  uint16_t nextUsed_ = 0;
};

class Device {
public:
  // `raise` interrupts the guest on the device's pin.
  Device(uint32_t type, uint64_t features, unsigned queues, Memory &memory,
         std::function<void()> raise);
  virtual ~Device() = default;

  uint32_t read(uint64_t offset, unsigned size);
  void write(uint64_t offset, unsigned size, uint32_t value);

  uint32_t type() const { return type_; }

  // Writes the device's state into a saved guest's record, under the machine's lock with the
  // processors paused: the transport's registers and the queues', and what the device keeps of its
  // own. False, having written nothing of use, if the device holds what the record cannot, which it
  // logs.
  virtual bool save(Saved &saved);

  // Reads it back into a device made as this one was, before the guest runs again. False if the
  // record does not fit it.
  virtual bool load(Loaded &loaded);

  // Waits, with the machine's lock in `held`, until the device carries out nothing outside the
  // lock, before save. False if it is still busy after a few seconds.
  virtual bool settle(std::unique_lock<std::mutex> &) { return true; }

protected:
  // The driver made buffers available in a queue.
  virtual void notified(unsigned queue) = 0;

  // The driver has started the device.
  virtual void started() {}

  // The driver reset the device: its queues are already reset.
  virtual void reset() {}

  // The device's configuration's `size` bytes from `offset`, and the driver's write of them.
  virtual uint32_t configuration(uint64_t offset, unsigned size);
  virtual void configure(uint64_t, unsigned, uint32_t) {}

  // Shared memory region `id`, guest physical addresses the device shows the driver: where it is
  // and how long, false where the device has none.
  virtual bool sharedMemory(uint32_t id, uint64_t &address, uint64_t &length) const;

  // Reads `size` bytes of `bytes` from `offset`, for configuration.
  static uint32_t field(const void *bytes, size_t length, uint64_t offset, unsigned size);

  // Tells the driver buffers were handed back.
  void used();

  // Tells the driver the configuration changed.
  void changed();

  // The features the driver accepted.
  uint64_t negotiated() const { return driverFeatures_; }

  bool running() const;
  Queue &queue(unsigned index) { return queues_[index]; }

  Memory &memory_;

private:
  uint32_t type_;
  uint64_t features_;
  std::vector<Queue> queues_;
  std::function<void()> raise_;
  uint32_t status_ = 0;
  uint32_t interruptStatus_ = 0;
  uint32_t generation_ = 0;
  uint32_t featureWord_ = 0;
  uint32_t driverFeatureWord_ = 0;
  uint64_t driverFeatures_ = 0;
  uint32_t selected_ = 0;
  uint32_t sharedSelected_ = 0;
};
} // namespace desktop::vms::worker::virtio
