/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest and virtual processor objects
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <kernel/guest.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/vmar.h>

namespace desktop::kernel {

GuestRef Guest::create(MemoryAccountRef account, VmarRef &memory) {
  return (new Guest(AddressSpace::createGuest(std::move(account), memory)))->makeShared<Guest>();
}

VcpuRef Guest::vcpu(uint32_t number) {
  if (number >= kGuestMostVcpus) {
    return nullptr;
  }

  Spinlock::Region lock(vcpuLock_);
  auto *vcpu = vcpus_[number];
  return (vcpu && vcpu->tryReference()) ? VcpuRef(vcpu, false) : nullptr;
}

Vcpu::Vcpu(GuestRef guest, uint32_t number)
    : guest_(std::move(guest)), number_(number), owner_(currentThread()->id()),
      wake_(&currentThread()->parking()) {}

Vcpu::~Vcpu() {
  Spinlock::Region lock(guest_->vcpuLock_);
  if (guest_->vcpus_[number_] == this) {
    guest_->vcpus_[number_] = nullptr;
  }
}

bool Vcpu::attach() {
  Spinlock::Region lock(guest_->vcpuLock_);
  if (guest_->vcpus_[number_]) {
    return false;
  }

  guest_->vcpus_[number_] = this;
  guest_->limit_.store(std::max(guest_->vcpuLimit(), number_ + 1), std::memory_order_relaxed);
  return true;
}

bool Vcpu::ownedByCaller() const { return currentThread()->id() == owner_; }

bool Vcpu::wanted() const { return kicked_.load() || currentThread()->wantedAtReturn(); }

void Vcpu::kick() {
  kicked_.store(true);
  notify();
}

void Vcpu::notify() {
  switch (activity_.load()) {
  case Activity::kOutside:
    break;

  case Activity::kInGuest:
    // Any interrupt would do. This one is always handled, and costs a look at what to run.
    invokeScheduler(processor_.load());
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

bool Vcpu::enterGuest() {
  processor_.store(static_cast<int>(currentPcb()->number));
  activity_.store(Activity::kInGuest);
  if (wanted()) {
    leaveGuest();
    return false;
  }
  return true;
}
} // namespace desktop::kernel
