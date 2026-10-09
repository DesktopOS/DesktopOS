/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory account
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/account.h>
#include <kernel/pageset.h>

namespace desktop::kernel {

// One lock for every account's pageset list and every pageset's choice of account. Taken only when
// a pageset is created, destroyed, mapped or moved, so it is not on any fault path.
//
// Outside both of a pageset's own locks: moving a charge reads the mappings, then moves the counts
// under the page lock. Nothing holding either takes this.
Spinlock ChargeLock;

namespace {
std::atomic<uint64_t> UnattributedPages;
} // namespace

MemoryAccountRef MemoryAccount::create() { return MemoryAccountRef(new MemoryAccount()); }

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

    pageset = PagesetRef(&found, false);
    previous = found.moveChargeLocked(found.oldestMapperLocked());
  }
}

uint64_t unattributedPagesetPages() { return UnattributedPages.load(std::memory_order_relaxed); }
} // namespace desktop::kernel
