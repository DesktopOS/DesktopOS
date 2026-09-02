/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   xHCI DMA rings
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <utility>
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
constexpr uint32_t kDirectionIn = 1 << 16;

constexpr unsigned kTrbNormal = 1;
constexpr unsigned kTrbSetup = 2;
constexpr unsigned kTrbData = 3;
constexpr unsigned kTrbStatus = 4;
constexpr unsigned kTrbLink = 6;
constexpr unsigned kTrbEnableSlot = 9;
constexpr unsigned kTrbDisableSlot = 10;
constexpr unsigned kTrbAddressDevice = 11;
constexpr unsigned kTrbConfigureEndpoint = 12;
constexpr unsigned kTrbEvaluateContext = 13;
constexpr unsigned kTrbResetEndpoint = 14;
constexpr unsigned kTrbSetDequeue = 16;
constexpr unsigned kTrbTransferEvent = 32;
constexpr unsigned kTrbCommandCompletion = 33;
constexpr unsigned kTrbPortStatus = 34;

constexpr unsigned kCompletionSuccess = 1;
constexpr unsigned kCompletionStall = 6;
constexpr unsigned kCompletionShort = 13;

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
  bool take(Trb &event);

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

class AsyncMutex {
public:
  class Guard {
  public:
    Guard() = default;
    explicit Guard(AsyncMutex *mutex) : mutex_(mutex) {}
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
    Guard(Guard &&other) noexcept : mutex_(std::exchange(other.mutex_, nullptr)) {}
    ~Guard();

  private:
    AsyncMutex *mutex_ = nullptr;
  };

  class Awaiter {
  public:
    explicit Awaiter(AsyncMutex &mutex) : mutex_(mutex) {}
    bool await_ready();
    void await_suspend(std::coroutine_handle<> waiter);
    Guard await_resume() { return Guard(&mutex_); }

  private:
    AsyncMutex &mutex_;
  };

  explicit AsyncMutex(base::Executor &executor) : executor_(executor) {}
  Awaiter lock() { return Awaiter(*this); }

private:
  void unlock();
  base::Executor &executor_;
  bool locked_ = false;
  std::deque<std::coroutine_handle<>> waiters_;
  friend class Guard;
  friend class Awaiter;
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
