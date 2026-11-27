/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory account
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <algorithm>
#include <kernel/account.h>
#include <kernel/pageset.h>

namespace desktop::kernel {

// One lock for every account's pageset list and every pageset's choice of account. Taken only when
// a pageset is created, destroyed, mapped or moved, so it is not on any fault path.
//
// Outside both of a pageset's own locks: moving a charge reads the mappings, then moves the counts
// under the page lock. Nothing holding either takes this.
Spinlock ChargeLock{"memory charge"};

namespace {
std::atomic<uint64_t> UnattributedPages;
} // namespace

MemoryAccountRef MemoryAccount::create() {
  MemoryAccountRef account(new MemoryAccount());
  account->kernelLimit_.store(defaultKernelLimit(), std::memory_order_relaxed);
  return account;
}

uint64_t defaultKernelLimit() {
  constexpr uint64_t kFloor = uint64_t{16} << 20;
  return std::max(kFloor, totalPageCount() * kPageSize / 16);
}

bool MemoryAccount::chargeKernel(uint64_t bytes) {
  auto limit = kernelLimit();
  auto held = kernelBytes_.load(std::memory_order_relaxed);
  do {
    if (limit && ((held + bytes) > limit)) {
      return false;
    }
  } while (!kernelBytes_.compare_exchange_weak(held, held + bytes, std::memory_order_relaxed));

  return true;
}

void MemoryAccount::countKernel(MemoryAccount *account, int64_t bytes) {
  if (account) {
    account->kernelBytes_.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);
  }
}

KernelCharge::KernelCharge(KernelCharge &&other) noexcept
    : account_(std::move(other.account_)), bytes_(other.bytes_) {
  other.bytes_ = 0;
}

KernelCharge &KernelCharge::operator=(KernelCharge &&other) noexcept {
  if (this != &other) {
    release();
    account_ = std::move(other.account_);
    bytes_ = other.bytes_;
    other.bytes_ = 0;
  }

  return *this;
}

bool KernelCharge::take(MemoryAccount *account, uint64_t bytes) {
  if (!account) {
    return true;
  }

  if (!account->chargeKernel(bytes)) {
    return false;
  }

  account_ = account;
  bytes_ += bytes;
  return true;
}

void KernelCharge::moveTo(MemoryAccount *to) {
  MemoryAccount::countKernel(account_.get(), -static_cast<int64_t>(bytes_));
  if (!to) {
    account_ = nullptr;
    bytes_ = 0;
    return;
  }

  MemoryAccount::countKernel(to, static_cast<int64_t>(bytes_));
  account_ = to;
}

void KernelCharge::grow(uint64_t bytes) {
  if (account_) {
    MemoryAccount::countKernel(account_.get(), static_cast<int64_t>(bytes));
    bytes_ += bytes;
  }
}

void KernelCharge::shrink(uint64_t bytes) {
  assert(bytes <= bytes_);
  MemoryAccount::countKernel(account_.get(), -static_cast<int64_t>(bytes));
  bytes_ -= bytes;
}

void KernelCharge::release() {
  MemoryAccount::countKernel(account_.get(), -static_cast<int64_t>(bytes_));
  account_ = nullptr;
  bytes_ = 0;
}

void intrusive_ptr_add_ref(MemoryAccount *account) {
  account->references_.fetch_add(1, std::memory_order_relaxed);
}

void intrusive_ptr_release(MemoryAccount *account) {
  if (account->references_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    delete account;
  }
}

// The counts are unsigned and the changes signed, so a decrease is added as its two's complement.
void MemoryAccount::count(MemoryAccount *account, int64_t pages, int64_t compressed,
                          int64_t bytes) {
  if (!account) {
    UnattributedPages.fetch_add(static_cast<uint64_t>(pages), std::memory_order_relaxed);
    return;
  }

  account->pagesetPages_.fetch_add(static_cast<uint64_t>(pages), std::memory_order_relaxed);
  account->pagesetCompressed_.fetch_add(static_cast<uint64_t>(compressed),
                                        std::memory_order_relaxed);
  account->pagesetCompressedBytes_.fetch_add(static_cast<uint64_t>(bytes),
                                             std::memory_order_relaxed);
}

void MemoryAccount::close() {
  // One pageset per pass, so an exit holding thousands does not keep the lock for all of them.
  for (;;) {
    // Released after the lock, since dropping the last reference to either runs a destructor that
    // takes it.
    PagesetRef pageset;
    MemoryAccountRef previous;
    MemoryAccountRef lender;

    Spinlock::Region lock(ChargeLock);
    open_ = false;
    if (pagesets_.empty()) {
      return;
    }

    auto &found = static_cast<Pageset &>(pagesets_.front());
    pagesets_.pop_front();

    // Its last reference is gone and it is waiting in its destructor for this lock. The destructor
    // removes its counts from this account itself.
    if (!found.tryReference()) {
      continue;
    }

    // A pageset a service passed on, such as a client's file in /tmp, goes back to that service if
    // nothing else maps it, rather than becoming nobody's while the service still holds it.
    pageset = PagesetRef(&found, false);
    auto *heir = found.oldestMapperLocked();
    if (!heir) {
      lender = found.takeLenderLocked();
      if (lender && lender->open_) {
        heir = lender.get();
      }
    }
    previous = found.moveChargeLocked(heir);
  }
}

uint64_t unattributedPagesetPages() { return UnattributedPages.load(std::memory_order_relaxed); }
} // namespace desktop::kernel
