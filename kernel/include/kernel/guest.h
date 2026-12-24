/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest and virtual processor objects
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/guest.h>
#include <boost/intrusive_ptr.hpp>
#include <kernel/address_space.h>
#include <kernel/object.h>
#include <kernel/semaphore.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {

class Vcpu;
typedef boost::intrusive_ptr<Vcpu> VcpuRef;

class Guest;
typedef boost::intrusive_ptr<Guest> GuestRef;

// Whether every processor can run guests. Settled as the processors start.
bool guestsSupported();

// A virtual machine: its physical memory and its processors. See common-include/base/system/guest.h
// for the contract and kernel/guests.md for the design.
class Guest : public Object {
public:
  using Rights = GuestRights;

  ObjectType type() const override { return ObjectType::kGuest; }

  // `account` pays for the guest's memory and tables, and `memory` receives the reservation that is
  // all of it. With `monitorInterrupts`, the monitor keeps the processors' interrupt controllers
  // (kGuestMonitorInterrupts).
  static GuestRef create(MemoryAccountRef account, bool monitorInterrupts, VmarRef &memory);

  bool monitorInterrupts() const { return monitorInterrupts_; }

  AddressSpace &memory() const { return *memory_; }

  // The processor with this number, or null.
  VcpuRef vcpu(uint32_t number);

  // Above every processor's number.
  uint32_t vcpuLimit() const { return limit_.load(std::memory_order_relaxed); }

private:
  friend class Vcpu;

  Guest(AddressSpaceRef memory, bool monitorInterrupts)
      : memory_(std::move(memory)), monitorInterrupts_(monitorInterrupts) {}

  const AddressSpaceRef memory_;
  const bool monitorInterrupts_;

  // Not references: a processor holds its guest, and takes itself off here as it is destroyed.
  Spinlock vcpuLock_{"guest vcpus"};
  Vcpu *vcpus_[kGuestMostVcpus] = {};
  std::atomic<uint32_t> limit_{0};
};

// One of a guest's processors. The architecture supplies the class that runs it; here are who may,
// and how another thread gets its attention.
class Vcpu : public Object {
public:
  using Rights = VcpuRights;

  ObjectType type() const override { return ObjectType::kVcpu; }

  ~Vcpu() override;

  // Makes a processor for the calling thread to run. Null if the guest has one with this number.
  static VcpuRef create(const GuestRef &guest, uint32_t number);

  uint32_t number() const { return number_; }

  // What create holds in pages and in the object, for its charge.
  static uint64_t kernelBytes();

  // Whether the calling thread is the one that may run this.
  bool ownedByCaller() const;

  // Whether the monitor keeps this processor's interrupt controller.
  bool monitorInterrupts() const { return guest_->monitorInterrupts(); }

  // The calls of the same names, with everything in kernel memory. `exit.changes` and what it names
  // are the monitor's when runGuest is called.
  //
  // The caller has claimed the processor's state for all three.
  virtual SystemCallError runGuest(VcpuExit &exit) = 0;
  virtual SystemCallError readState(VcpuStateKind kind, void *state) = 0;
  virtual SystemCallError writeState(VcpuStateKind kind, const void *state) = 0;

  // Raises an interrupt, from any thread: vcpuInterrupt's arguments, checked.
  virtual void interrupt(uint32_t vector, uint8_t priority) = 0;

  // Makes runGuest return, or its next call if it is not running. From any thread.
  void kick();

  // The scheduler is switching this processor's thread out of runGuest, and has its address space
  // loaded still. With interrupts off. Called on x86_64 alone (unloadGuest).
  virtual void switchedAway() {}

  // The processor's state, which one thread at a time reads, writes or runs.
  class Claim : private boost::noncopyable {
  public:
    explicit Claim(Vcpu &vcpu) : vcpu_(vcpu), held_(!vcpu.claimed_.exchange(true)) {}
    ~Claim() {
      if (held_) {
        vcpu_.claimed_.store(false);
      }
    }

    explicit operator bool() const { return held_; }

  private:
    Vcpu &vcpu_;
    const bool held_;
  };

protected:
  Vcpu(GuestRef guest, uint32_t number);

  Guest &guest() const { return *guest_; }

  // What follows is the handshake between the thread running the guest and those that want it out.
  // A wanter records what it wants (a kick, an interrupt) and then reads `activity_`; the runner
  // writes `activity_` and then looks for what is wanted. Both are sequentially consistent, so one
  // of the two sees the other.

  // Gets the runner to look again: interrupts its processor, or wakes it. `interrupt` is called
  // with the number of the processor, for one that can be told without bringing the guest out.
  void notify();
  template <typename Interrupt> void notify(Interrupt interrupt) {
    switch (activity_.load()) {
    case Activity::kOutside:
      break;

    case Activity::kInGuest:
      interrupt(processor_.load());
      break;

    case Activity::kHalted: {
      auto expected = Activity::kHalted;
      if (activity_.compare_exchange_strong(expected, Activity::kOutside)) {
        wake_->release();
      }
      break;
    }
    }
  }

  // Says that this processor is about to run the guest. Interrupts are off, and stay off until
  // leaveGuest. False, having left again, if the runner has been told to return.
  bool enterGuest();
  void leaveGuest() { activity_.store(Activity::kOutside); }

  // Blocks the runner, for at most `timeout` microseconds or until told if that is negative, unless
  // `ready` says there is no need. Can return early.
  template <typename Ready> void halt(int64_t timeout, Ready ready) {
    activity_.store(Activity::kHalted);
    auto woken = false;
    if (!ready() && !wanted()) {
      woken = wake_->wait(timeout);
    }

    // Whoever changed the activity first also signals, perhaps not yet. Take the signal if it is
    // here; one that comes later wakes this thread's next wait, all of which check again.
    auto expected = Activity::kHalted;
    if (!activity_.compare_exchange_strong(expected, Activity::kOutside) && !woken) {
      wake_->wait(0);
    }
  }

  // Whether the runner must return to the monitor: it was kicked, or its thread is to stop or end.
  bool wanted() const;

  // The stolen time record's address in the monitor (VcpuParavirtualState::stolenTime), zero for
  // none, and what the runner calls before each entry to write the time where the guest reads it.
  static bool validStolenTime(uint64_t address);
  void setStolenTime(uint64_t address);
  uint64_t stolenTime() const { return stolenAddress_; }
  void updateStolenTime();

  // Answers a kick. Once, so that a later run is not ended by it too.
  void clearKick() { kicked_.store(false); }

private:
  enum class Activity : uint8_t { kOutside, kInGuest, kHalted };

  // Adds the processor to its guest, or returns false if the number is taken.
  bool attach();

  const GuestRef guest_;
  const uint32_t number_;

  // The thread this was made by. An ID, since the thread can end first and its address be
  // another's.
  const uint64_t owner_;

  // That thread's, which every wait of its kind uses; see Thread::parking.
  const SemaphoreRef wake_;

  std::atomic<bool> claimed_{false};
  std::atomic<bool> kicked_{false};
  std::atomic<Activity> activity_{Activity::kOutside};

  // Where the guest runs, while it does.
  std::atomic<int> processor_{0};

  // The time in the stolen time record is `stolenBase_` more than the runner's delay
  // (Thread::delayMicroseconds), in nanoseconds. That is settled at its first entry after the
  // address is set, from what the record holds, and `stolenWritten_` is the delay last written;
  // x86_64's record also has a version. All under the claim.
  uint64_t stolenAddress_ = 0;
  bool stolenBased_ = false;
  uint64_t stolenBase_ = 0;
  uint64_t stolenWritten_ = 0;
  uint32_t stolenVersion_ = 0;
};
} // namespace desktop::kernel
