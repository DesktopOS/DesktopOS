/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A guest processor's local APIC
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>

// The local interrupt controller and timer of one guest processor, in x2APIC mode. Only the
// registers and the rules for choosing an interrupt are here, so that they can be tested on the
// build machine (guest_apic_test.cpp); guest.cpp reads the clock, delivers what this chooses and
// wakes a halted processor. See kernel/guests.md#interrupts.

namespace desktop::kernel {

class GuestApic {
public:
  // Vectors below this belong to exceptions, and the controller refuses to send or raise them.
  static constexpr unsigned kFirstVector = 16;

  static constexpr uint64_t kNever = ~uint64_t{0};

  // The destination that names every processor.
  static constexpr uint32_t kEveryone = 0xffffffff;

  // The rate the timer's counting modes run at before the guest's divisor, in cycles a millisecond.
  static constexpr uint64_t kTimerCycles = 1000000;

  // The shortest period a periodic timer runs at, in microseconds, whatever the guest asks for:
  // each expiry is an interrupt on the host's processor.
  static constexpr uint64_t kLeastPeriod = 100;

  // Registers, as the low byte of their MSR numbers, 0x800 on.
  enum Register : uint32_t {
    kId = 0x02,
    kVersion = 0x03,
    kTaskPriority = 0x08,
    kProcessorPriority = 0x0a,
    kEndOfInterrupt = 0x0b,
    kLogicalDestination = 0x0d,
    kSpurious = 0x0f,
    kInService = 0x10,
    kTriggerMode = 0x18,
    kRequest = 0x20,
    kErrorStatus = 0x28,
    kInterruptCommand = 0x30,
    kLvtTimer = 0x32,
    kLvtThermal = 0x33,
    kLvtPerformance = 0x34,
    kLvtLint0 = 0x35,
    kLvtLint1 = 0x36,
    kLvtError = 0x37,
    kInitialCount = 0x38,
    kCurrentCount = 0x39,
    kDivide = 0x3e,
    kSelfInterrupt = 0x3f,
  };

  // What a register write needs of whoever keeps the guest's processors.
  enum class Write {
    // Nothing more.
    kDone,

    // An interrupt to send, described by the value written to kInterruptCommand.
    kSend,

    // A command that is not an ordinary interrupt, written there too.
    kCommand,

    // A general protection exception: no such register, one that cannot be written, or a reserved
    // value.
    kRefused,
  };

  // Where an interrupt command sends its interrupt.
  struct Destination {
    enum class Kind { kOne, kSelf, kAll, kOthers } kind;
    uint32_t id;
    bool logical;
  };

  // `posted` is where interrupts raised are kept, eight words, for a processor that takes them from
  // there itself (lend). Without, they are kept here.
  GuestApic(uint32_t id, uint64_t cyclesPerMillisecond, std::atomic<uint32_t> *posted = nullptr)
      : id_(id), cycles_(cyclesPerMillisecond), request_(posted ? posted : kept_) {}

  // The three below may be called by any thread; everything else only by the one running the guest
  // processor. Raising an interrupt comes before reading whether the processor runs or waits, which
  // is what the sequentially consistent accesses to it are for.

  // Raises an interrupt, unless the controller is off.
  void raise(uint8_t vector) {
    if (enabled()) {
      request_[vector / 32].fetch_or(1u << (vector % 32));
    }
  }

  // Whether a command's destination names this processor.
  bool named(const Destination &to) const {
    if (to.id == kEveryone) {
      return true;
    }
    if (!to.logical) {
      return to.id == id_;
    }
    return ((to.id >> 16) == (logicalId() >> 16)) && (to.id & logicalId() & 0xffff);
  }

  uint32_t id() const { return id_; }

  static Destination destinationOf(uint64_t command) {
    constexpr Destination::Kind kShorthands[] = {Destination::Kind::kOne, Destination::Kind::kSelf,
                                                 Destination::Kind::kAll,
                                                 Destination::Kind::kOthers};
    return {kShorthands[(command >> 18) & 3], static_cast<uint32_t>(command >> 32),
            (command & (1u << 11)) != 0};
  }

  // Whether a command goes to only the first of the processors it names.
  static bool toFirstOnly(uint64_t command) { return ((command >> 8) & 7) == kLowestPriority; }

  // The highest interrupt raised that is above what is being serviced, or -1. The task priority may
  // still hold it back, and the guest's interrupt flag is not known here.
  int waiting() const {
    auto vector = highest(request_);
    return ((vector >= 0) && ((vector >> 4) > (std::max(highest(service_), 0) >> 4))) ? vector : -1;
  }

  // The same, if the task priority allows it too: what the guest would take with interrupts on.
  int deliverable() const {
    auto vector = waiting();
    return ((vector >= 0) && ((vector >> 4) > (taskPriority_ >> 4))) ? vector : -1;
  }

  // Moves an interrupt deliverable() chose from raised to being serviced.
  void accept(uint8_t vector) {
    request_[vector / 32].fetch_and(~(1u << (vector % 32)));
    service_[vector / 32] |= 1u << (vector % 32);
  }

  // Ends the highest interrupt being serviced, as a write of kEndOfInterrupt does.
  void end() {
    if (auto vector = highest(service_); vector >= 0) {
      service_[vector / 32] &= ~(1u << (vector % 32));
    }
  }

  // For a processor that chooses, delivers and ends the guest's interrupts itself while the guest
  // runs (kernel/guests.md#delivery-by-the-processor), from a page with each register at 16 times
  // its number. lend moves the interrupts raised there, copies those in service and the task
  // priority, which the processor works from and changes, and the registers the guest only reads,
  // and returns the highest raised with the highest in service above it, as Intel's guest interrupt
  // status has them. takeBack reads back what can have changed once the guest has left. An
  // interrupt raised between the two waits in `posted` for the processor to be told of it, or for
  // the next lend.
  uint16_t lend(uint8_t *page) {
    unsigned raised = 0;
    for (unsigned i = 0; i < 8; ++i) {
      uint32_t bits = request_[i].load() ? request_[i].exchange(0) : 0;
      if (bits) {
        raised = i * 32 + 31 - static_cast<unsigned>(std::countl_zero(bits));
      }
      registerOn(page, kRequest + i) = bits;
      registerOn(page, kInService + i) = service_[i];
    }
    registerOn(page, kTaskPriority) = taskPriority_;
    registerOn(page, kId) = id_;
    registerOn(page, kVersion) = kVersionValue;
    registerOn(page, kLogicalDestination) = logicalId();
    return static_cast<uint16_t>((std::max(highest(service_), 0) << 8) | raised);
  }

  void takeBack(uint8_t *page) {
    for (unsigned i = 0; i < 8; ++i) {
      if (auto &bits = registerOn(page, kRequest + i)) {
        request_[i].fetch_or(bits);
        bits = 0;
      }
      service_[i] = registerOn(page, kInService + i);
    }
    taskPriority_ = static_cast<uint8_t>(registerOn(page, kTaskPriority));
  }

  // A register on such a page.
  static uint32_t &registerOn(uint8_t *page, uint32_t reg) {
    return *reinterpret_cast<uint32_t *>(page + size_t{reg} * 16);
  }

  // Whether one interrupt is being serviced and none is raised: ending it then changes nothing that
  // has to be looked at before the next exit.
  bool endCanWait() const {
    unsigned serviced = 0;
    for (auto bits : service_) {
      serviced += std::popcount(bits);
    }
    return (serviced == 1) && (highest(request_) < 0);
  }

  // The task priority's class, which is all of it cr8 holds.
  uint8_t taskClass() const { return taskPriority_ >> 4; }
  void setTaskClass(uint8_t level) {
    if (level != taskClass()) {
      taskPriority_ = static_cast<uint8_t>(level << 4);
    }
  }

  // Raises the timer's interrupt if it has expired by `now`. `now` here and below counts the host's
  // cycles.
  void update(uint64_t now) {
    if (now < expiry_) {
      return;
    }

    raiseLocal(lvt_[0]);
    if (timerMode() == kPeriodic) {
      // From the last expiry, so that the period does not drift, skipping those that went by.
      expiry_ += ((now - expiry_) / period_ + 1) * period_;
    } else {
      expiry_ = kNever;
      deadline_ = 0;
    }
  }

  // When the timer will next raise an interrupt, or kNever: not while its entry is masked, when it
  // runs without anyone having to look.
  uint64_t expiry() const { return (lvt_[0] & kMasked) ? kNever : expiry_; }

  // The deadline register, MSR 0x6e0, in the guest's own count, which reads `guestNow` at `now`.
  // Written outside its mode it does nothing, and reads zero.
  uint64_t deadline() const { return deadline_; }
  void setDeadline(uint64_t deadline, uint64_t guestNow, uint64_t now) {
    if (timerMode() != kDeadline) {
      return;
    }

    deadline_ = deadline;
    expiry_ = deadline ? after(now, (deadline > guestNow) ? deadline - guestNow : 0) : kNever;
  }

  // Keeps a deadline at the same reading of the guest's count after the guest changed the count.
  void countChanged(uint64_t guestNow, uint64_t now) {
    if (deadline_) {
      setDeadline(deadline_, guestNow, now);
    }
  }

  // Copies the whole controller out, or replaces it, for a monitor that moves the processor:
  // VcpuInterruptState's fields of the same names. The timer's expiry is in the guest's count,
  // which reads `toGuest` more than the host's cycles. restore refuses what a register write would,
  // and a vector below kFirstVector raised or in service, and changes nothing then.
  template <typename State> void save(State &state, uint64_t toGuest) const {
    state.taskPriority = taskPriority_;
    state.spurious = spurious_.load();
    state.errorStatus = errorStatus_;
    state.errors = errors_;
    std::copy(std::begin(lvt_), std::end(lvt_), std::begin(state.lvt));
    state.initialCount = initialCount_;
    state.divide = divide_;
    for (unsigned i = 0; i < 8; ++i) {
      state.request[i] = request_[i].load();
      state.service[i] = service_[i];
    }
    state.command = command_;
    state.timerExpiry = (expiry_ == kNever) ? kNever : expiry_ + toGuest;
    state.deadline = deadline_;
  }

  template <typename State> bool restore(const State &state, uint64_t toGuest) {
    constexpr uint64_t kCommandBits = 0xffffffff'000ccfff;
    constexpr uint32_t kErrorBits = kSentIllegalVector | kReceivedIllegalVector;
    auto valid = (state.taskPriority <= 0xff) && !(state.spurious & ~kSpuriousBits) &&
                 !(state.errorStatus & ~kErrorBits) && !(state.errors & ~kErrorBits) &&
                 !(state.divide & ~0xbu) && !(state.command & ~kCommandBits) &&
                 !(state.request[0] & 0xffff) && !(state.service[0] & 0xffff);
    for (unsigned i = 0; valid && (i < kLvtCount); ++i) {
      auto allowed = i ? 0x1a7ffu : 0x700ffu;
      valid = !(state.lvt[i] & ~allowed) && (i || (((state.lvt[i] >> 17) & 3) != kReservedMode));
    }
    if (!valid) {
      return false;
    }

    taskPriority_ = static_cast<uint8_t>(state.taskPriority);
    spurious_.store(state.spurious);
    errorStatus_ = state.errorStatus;
    errors_ = state.errors;
    std::copy(std::begin(state.lvt), std::end(state.lvt), std::begin(lvt_));
    initialCount_ = state.initialCount;
    divide_ = state.divide;
    for (unsigned i = 0; i < 8; ++i) {
      request_[i].store(state.request[i]);
      service_[i] = state.service[i];
    }
    command_ = state.command;
    expiry_ = (state.timerExpiry == kNever) ? kNever : state.timerExpiry - toGuest;
    deadline_ = state.deadline;
    period_ = (initialCount_ && (timerMode() == kPeriodic)) ? countingPeriod() : 1;
    return true;
  }

  // False for a register that does not exist or cannot be read.
  bool read(uint32_t reg, uint64_t now, uint64_t &value) {
    value = 0;
    switch (reg) {
    case kId:
      value = id_;
      return true;
    case kVersion:
      value = kVersionValue;
      return true;
    case kTaskPriority:
      value = taskPriority_;
      return true;
    case kProcessorPriority: {
      auto service = static_cast<unsigned>(std::max(highest(service_), 0));
      value = ((taskPriority_ >> 4) >= (service >> 4)) ? taskPriority_ : (service & 0xf0);
      return true;
    }
    case kLogicalDestination:
      value = logicalId();
      return true;
    case kSpurious:
      value = spurious_.load();
      return true;
    case kErrorStatus:
      value = errorStatus_;
      return true;
    case kInterruptCommand:
      value = command_;
      return true;
    case kInitialCount:
      value = initialCount_;
      return true;
    case kCurrentCount:
      value = currentCount(now);
      return true;
    case kDivide:
      value = divide_;
      return true;
    }

    if ((reg >= kInService) && (reg < kInService + 8)) {
      value = service_[reg - kInService];
      return true;
    }
    // Every interrupt is an edge, so the trigger modes read zero.
    if ((reg >= kTriggerMode) && (reg < kTriggerMode + 8)) {
      return true;
    }
    if ((reg >= kRequest) && (reg < kRequest + 8)) {
      value = request_[reg - kRequest].load();
      return true;
    }
    if ((reg >= kLvtTimer) && (reg < kLvtTimer + kLvtCount)) {
      value = lvt_[reg - kLvtTimer];
      return true;
    }
    return false;
  }

  Write write(uint32_t reg, uint64_t value, uint64_t now) {
    // Every register but this one is 32 bits wide.
    if (reg == kInterruptCommand) {
      return command(value);
    }
    if (value >> 32) {
      return Write::kRefused;
    }

    auto low = static_cast<uint32_t>(value);
    switch (reg) {
    case kTaskPriority:
      if (low > 0xff) {
        return Write::kRefused;
      }
      taskPriority_ = static_cast<uint8_t>(low);
      return Write::kDone;

    case kEndOfInterrupt:
      if (low) {
        return Write::kRefused;
      }
      end();
      return Write::kDone;

    case kSpurious:
      if (low & ~kSpuriousBits) {
        return Write::kRefused;
      }
      spurious_.store(low);
      if (!enabled()) {
        for (auto &entry : lvt_) {
          entry |= kMasked;
        }
      }
      return Write::kDone;

    case kErrorStatus:
      if (low) {
        return Write::kRefused;
      }
      errorStatus_ = errors_;
      errors_ = 0;
      return Write::kDone;

    case kInitialCount:
      if (timerMode() != kDeadline) {
        initialCount_ = low;
        startCounting(now);
      }
      return Write::kDone;

    case kDivide:
      if (low & ~0xbu) {
        return Write::kRefused;
      }
      divide_ = low;
      startCounting(now);
      return Write::kDone;

    case kSelfInterrupt:
      if (low > 0xff) {
        return Write::kRefused;
      }
      if (low < kFirstVector) {
        report(kSentIllegalVector);
      } else {
        raise(static_cast<uint8_t>(low));
      }
      return Write::kDone;
    }

    if ((reg >= kLvtTimer) && (reg < kLvtTimer + kLvtCount)) {
      return writeLvt(reg - kLvtTimer, low);
    }
    return Write::kRefused;
  }

private:
  static constexpr unsigned kLvtCount = 6;
  static constexpr uint32_t kMasked = 1u << 16;

  // Version 0x14, with kLvtCount entries in the local vector table.
  static constexpr uint32_t kVersionValue = 0x14 | ((kLvtCount - 1) << 16);

  // The vector and the bit that turns the controller on. Focus checking and the rest are reserved
  // in x2APIC mode, or say something of level-triggered interrupts, which there are none of.
  static constexpr uint32_t kSpuriousBits = 0x1ff;
  static constexpr uint32_t kEnabled = 1u << 8;

  enum TimerMode : uint32_t { kOneShot, kPeriodic, kDeadline, kReservedMode };

  // Delivery modes of an interrupt command.
  static constexpr unsigned kFixed = 0;
  static constexpr unsigned kLowestPriority = 1;

  static constexpr uint32_t kSentIllegalVector = 1u << 5;
  static constexpr uint32_t kReceivedIllegalVector = 1u << 6;

  bool enabled() const { return spurious_.load() & kEnabled; }

  // The cluster above the processor's bit within it, as x2APIC mode derives it from the ID.
  uint32_t logicalId() const { return ((id_ >> 4) << 16) | (1u << (id_ & 0xf)); }

  // The highest vector set, or -1.
  template <typename Word> static int highest(const Word *words) {
    for (int word = 7; word >= 0; --word) {
      if (uint32_t bits = words[word]) {
        return word * 32 + 31 - std::countl_zero(bits);
      }
    }
    return -1;
  }

  static uint64_t after(uint64_t now, uint64_t cycles) {
    return (cycles >= kNever - now) ? kNever : now + cycles;
  }

  // Raises the interrupt of a local vector table entry.
  void raiseLocal(uint32_t entry) {
    if (entry & kMasked) {
      return;
    }
    auto vector = static_cast<uint8_t>(entry);
    if (vector < kFirstVector) {
      report(kReceivedIllegalVector);
    } else {
      raise(vector);
    }
  }

  // Notes an error, which the guest finds by writing the error status register.
  void report(uint32_t error) {
    errors_ |= error;
    auto entry = lvt_[kLvtError - kLvtTimer];
    if (!(entry & kMasked) && (static_cast<uint8_t>(entry) >= kFirstVector)) {
      raise(static_cast<uint8_t>(entry));
    }
  }

  Write command(uint64_t value) {
    // The vector, delivery and destination modes, level, trigger mode, shorthand and destination.
    constexpr uint64_t kBits = 0xffffffff'000ccfff;
    if (value & ~kBits) {
      return Write::kRefused;
    }

    command_ = value;
    auto mode = (value >> 8) & 7;
    if ((mode != kFixed) && (mode != kLowestPriority)) {
      return Write::kCommand;
    }
    if (static_cast<uint8_t>(value) < kFirstVector) {
      report(kSentIllegalVector);
      return Write::kDone;
    }
    return Write::kSend;
  }

  Write writeLvt(unsigned index, uint32_t value) {
    // The timer's entry has a mode where the others have a delivery mode, a polarity and a trigger
    // mode, none of which anything here raises an interrupt by.
    auto allowed = index ? 0x1a7ffu : 0x700ffu;
    if ((value & ~allowed) || (!index && (((value >> 17) & 3) == kReservedMode))) {
      return Write::kRefused;
    }

    auto before = timerMode();
    lvt_[index] = enabled() ? value : (value | kMasked);
    if (!index && (timerMode() != before)) {
      // A count carries on from one counting mode to the other, and nothing carries into or out of
      // the deadline mode.
      if ((before == kDeadline) || (timerMode() == kDeadline)) {
        initialCount_ = 0;
        deadline_ = 0;
        expiry_ = kNever;
      } else if (expiry_ != kNever) {
        period_ = countingPeriod();
      }
    }
    return Write::kDone;
  }

  uint32_t timerMode() const { return (lvt_[0] >> 17) & 3; }

  // The count's divisor: a power of two from the three bits the register spreads over four.
  uint64_t divisor() const {
    auto selector = (divide_ & 3) | ((divide_ & 8) >> 1);
    return (selector == 7) ? 1 : (uint64_t{2} << selector);
  }

  // The host cycles from the initial count to zero. At most 2^39 timer cycles, so this fits for any
  // host clock below 32 GHz.
  uint64_t countingCycles() const { return initialCount_ * divisor() * cycles_ / kTimerCycles; }

  uint64_t countingPeriod() const {
    return std::max(countingCycles(), kLeastPeriod * cycles_ / 1000);
  }

  void startCounting(uint64_t now) {
    if (timerMode() == kDeadline) {
      return;
    }
    if (!initialCount_) {
      expiry_ = kNever;
      return;
    }

    period_ = countingPeriod();
    expiry_ = after(now, (timerMode() == kPeriodic) ? period_ : countingCycles());
  }

  uint32_t currentCount(uint64_t now) {
    update(now);
    if ((timerMode() == kDeadline) || (expiry_ == kNever)) {
      return 0;
    }

    // Rounded up, so that a count still running never reads zero, and never above where it began,
    // as a lengthened period would.
    auto count = ((expiry_ - now) * kTimerCycles / cycles_ + divisor() - 1) / divisor();
    return static_cast<uint32_t>(std::clamp<uint64_t>(count, 1, initialCount_));
  }

  const uint32_t id_;
  const uint64_t cycles_;

  // Interrupts raised and not yet taken, the one set other threads change, here or where the
  // constructor was told.
  std::atomic<uint32_t> kept_[8] = {};
  std::atomic<uint32_t> *const request_;
  uint32_t service_[8] = {};

  // The state after a reset: off, with every entry masked.
  std::atomic<uint32_t> spurious_{0xff};
  uint32_t lvt_[kLvtCount] = {kMasked, kMasked, kMasked, kMasked, kMasked, kMasked};

  uint8_t taskPriority_ = 0;
  uint32_t errors_ = 0;
  uint32_t errorStatus_ = 0;
  uint64_t command_ = 0;

  uint32_t initialCount_ = 0;
  uint32_t divide_ = 0;

  // When the timer expires, in host cycles, and the period it repeats at.
  uint64_t expiry_ = kNever;
  uint64_t period_ = 1;
  uint64_t deadline_ = 0;
};
} // namespace desktop::kernel
