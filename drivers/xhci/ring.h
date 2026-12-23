/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   xHCI DMA rings
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <coroutine>
#include <cstdint>
#include <vector>

namespace desktop::xhci {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kBoundary = 0x10000;

struct Trb {
  uint64_t parameter = 0;
  uint32_t status = 0;
  uint32_t control = 0;
};
static_assert(sizeof(Trb) == 16);

constexpr uint32_t trbType(unsigned type) { return type << 10; }
constexpr uint32_t kCycle = 1;
constexpr uint32_t kToggleCycle = 1 << 1;
constexpr uint32_t kInterruptOnShort = 1 << 2;
constexpr uint32_t kInterruptOnCompletion = 1 << 5;
constexpr uint32_t kImmediateData = 1 << 6;

// The event a transfer completes with is posted without an interrupt (xHCI 1.0 and later).
constexpr uint32_t kBlockEventInterrupt = 1 << 9;

// An isochronous transfer runs in the first interval the controller can still make.
constexpr uint32_t kStartAsSoonAsPossible = 1u << 31;
constexpr uint32_t kDirectionIn = 1 << 16;

constexpr unsigned kTrbNormal = 1;
constexpr unsigned kTrbSetup = 2;
constexpr unsigned kTrbData = 3;
constexpr unsigned kTrbStatus = 4;
constexpr unsigned kTrbIsochronous = 5;
constexpr unsigned kTrbLink = 6;
constexpr unsigned kTrbEnableSlot = 9;
constexpr unsigned kTrbDisableSlot = 10;
constexpr unsigned kTrbAddressDevice = 11;
constexpr unsigned kTrbConfigureEndpoint = 12;
constexpr unsigned kTrbEvaluateContext = 13;
constexpr unsigned kTrbResetEndpoint = 14;
constexpr unsigned kTrbStopEndpoint = 15;
constexpr unsigned kTrbSetDequeue = 16;
constexpr unsigned kTrbTransferEvent = 32;
constexpr unsigned kTrbCommandCompletion = 33;
constexpr unsigned kTrbPortStatus = 34;

constexpr unsigned kCompletionSuccess = 1;
constexpr unsigned kCompletionStall = 6;
constexpr unsigned kCompletionShort = 13;

// An isochronous endpoint's ring had nothing queued when its interval came, for OUT and IN.
constexpr unsigned kCompletionRingUnderrun = 14;
constexpr unsigned kCompletionRingOverrun = 15;

// The controller did not get to one or more of an isochronous endpoint's transfers in time.
constexpr unsigned kCompletionMissedService = 23;

// What a command answers when the endpoint is in a state it does not apply to, such as Stop
// Endpoint for one that is halted (xHCI 1.2, 4.6.9).
constexpr unsigned kCompletionContextState = 19;

// What a Stop Endpoint command ends a transfer with: stopped partway, before it began, or after a
// short packet (xHCI 1.2, 4.6.9).
constexpr unsigned kCompletionStopped = 26;
constexpr unsigned kCompletionStoppedLengthInvalid = 27;
constexpr unsigned kCompletionStoppedShort = 28;

class DmaPool {
public:
  struct Allocation {
    uint8_t *memory = nullptr;
    uint64_t physical = 0;
    size_t size = 0;
  };

  void attach(uint8_t *memory, uint64_t physical, size_t size);
  Allocation allocate(size_t size, size_t alignment, size_t boundary = 0);
  void release(Allocation allocation);

private:
  struct FreeRange {
    size_t offset;
    size_t size;
  };
  uint8_t *memory_ = nullptr;
  uint64_t physical_ = 0;
  size_t size_ = 0;
  size_t used_ = 0;
  std::vector<FreeRange> free_;
};

class ProducerRing {
public:
  bool create(DmaPool &pool);
  void release(DmaPool &pool);
  void reset();
  uint64_t enqueue(Trb trb);

  uint64_t physical() const { return allocation_.physical; }
  bool cycle() const { return cycle_; }
  bool created() const { return trbs_ != nullptr; }

  // A TR dequeue pointer as Set TR Dequeue Pointer takes it, the cycle state in bit 0: for the TRB
  // enqueue returned `trb` for, or for where the next will go.
  uint64_t pointerTo(uint64_t trb) const;
  uint64_t next() const { return (allocation_.physical + index_ * sizeof(Trb)) | (cycle_ ? 1 : 0); }

private:
  static constexpr size_t kCount = kPageSize / sizeof(Trb);
  static constexpr size_t kUsable = kCount - 1;
  void writeLink();

  DmaPool::Allocation allocation_;
  volatile Trb *trbs_ = nullptr;
  size_t index_ = 0;
  bool cycle_ = true;
};

class EventRing {
public:
  bool create(DmaPool &pool);

  // Empties the ring for a controller that was reset and will write it from the start again.
  void reset();

  bool take(Trb &event);

  // Whether an event is waiting, without taking it. What tells a handler that the controller posted
  // something while the ring was being drained -- the one window in which it will raise no further
  // interrupt to say so.
  bool pending() const { return trbs_ && (((trbs_[index_].control & kCycle) != 0) == cycle_); }

  uint64_t physical() const { return allocation_.physical; }
  uint64_t dequeue() const { return allocation_.physical + index_ * sizeof(Trb); }
  static constexpr size_t count() { return kCount; }

private:
  static constexpr size_t kCount = kPageSize / sizeof(Trb);
  DmaPool::Allocation allocation_;
  volatile Trb *trbs_ = nullptr;
  size_t index_ = 0;
  bool cycle_ = true;
};

struct Completion {
  bool active = false;
  bool done = false;
  uint64_t expected = 0;
  unsigned requested = 0;
  unsigned code = 0;
  unsigned residual = 0;
  unsigned slot = 0;
  bool shortPacket = false;
  unsigned shortLength = 0;
  uint64_t serial = 0;
  bool timedOut = false;
  bool canceled = false;

  // Waits for as long as the device takes, with no deadline: an interrupt IN endpoint's poll, or a
  // patient bulk IN transfer (usb.capnp).
  bool waits = false;

  // When the interrupt whose event completed it arrived, or zero; see usb.capnp.
  uint64_t arrived = 0;
  std::coroutine_handle<> waiter;
};

class CompletionAwaiter {
public:
  explicit CompletionAwaiter(Completion &completion) : completion_(completion) {}
  bool await_ready() const { return completion_.done; }
  void await_suspend(std::coroutine_handle<> waiter) { completion_.waiter = waiter; }
  void await_resume() const {}

private:
  Completion &completion_;
};
} // namespace desktop::xhci
