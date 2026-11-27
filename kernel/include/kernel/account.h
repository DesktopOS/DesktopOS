/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory account
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>

namespace desktop::kernel {

class MemoryAccount;
typedef boost::intrusive_ptr<MemoryAccount> MemoryAccountRef;

void intrusive_ptr_add_ref(MemoryAccount *account);
void intrusive_ptr_release(MemoryAccount *account);

// A pageset's place in the list of pagesets its account pays for. A complete type of its own, so
// the list below does not need Pageset, which includes this header.
struct ChargeTag;
using ChargeHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ChargeTag>>;
struct ChargedPageset : public ChargeHook {};

// What one process pays for beyond the pages its address space owns: the pagesets charged to it,
// and the kernel memory held on its behalf. See "Pageset charges" and "Kernel memory charges" in
// kernel/memory/memory.md.
//
// Separate from AddressSpace, which owns one, because a charge can outlive the address space: a
// pageset holds a reference to the account it is charged to, and an address space holding the
// reference back would keep every page table of an exited process alive.
//
// Not an Object: nothing names an account with a handle.
class MemoryAccount : private boost::noncopyable {
public:
  static MemoryAccountRef create();

  friend void intrusive_ptr_add_ref(MemoryAccount *account);
  friend void intrusive_ptr_release(MemoryAccount *account);

  // Pages of pagesets charged to this account: resident ones, compressed ones, and the bytes those
  // occupy in the compressed store. Relaxed, like the address space's counters.
  uint64_t pagesetPages() const { return pagesetPages_.load(std::memory_order_relaxed); }
  uint64_t pagesetCompressedPages() const {
    return pagesetCompressed_.load(std::memory_order_relaxed);
  }
  uint64_t pagesetCompressedBytes() const {
    return pagesetCompressedBytes_.load(std::memory_order_relaxed);
  }

  // Kernel memory held on this account's behalf, in bytes: queued messages it wrote, bindings it
  // made, objects it created. An estimate of each item's size rather than an exact heap count; see
  // KernelCharge.
  uint64_t kernelBytes() const { return kernelBytes_.load(std::memory_order_relaxed); }

  // The most kernelBytes() may reach through a call that can refuse, or zero for no limit. Starts
  // at defaultKernelLimit().
  uint64_t kernelLimit() const { return kernelLimit_.load(std::memory_order_relaxed); }
  void setKernelLimit(uint64_t bytes) { kernelLimit_.store(bytes, std::memory_order_relaxed); }

  // Adds `bytes` unless that would pass the limit, and returns whether it did. Concurrent charges
  // each check against the total they see, so the limit holds exactly.
  bool chargeKernel(uint64_t bytes);

  // Adds or removes kernel bytes without checking the limit, for a charge that moves or is
  // released. Does nothing with no account.
  static void countKernel(MemoryAccount *account, int64_t bytes);

  // Ends the account when its process exits. No charge is accepted afterwards, and each pageset
  // still charged here moves to the account of its oldest surviving mapping, or else back to the
  // account that passed its charge here if that is still open, or else to none. Safe to call more
  // than once.
  void close();

  // A change in the pages charged to this account, or with no account, to unattributed memory.
  // Called by Pageset with its page lock held, which orders it against moving the charge.
  static void count(MemoryAccount *account, int64_t pages, int64_t compressed, int64_t bytes);

private:
  friend class Pageset;

  // Writes the counters directly, so Process::largest() ranks the test's values. Declared in
  // process/largest_test.cpp.
  friend void processLargestSelfTest();

  MemoryAccount() = default;

  std::atomic<uint32_t> references_ = 0;
  std::atomic<uint64_t> pagesetPages_ = 0;
  std::atomic<uint64_t> pagesetCompressed_ = 0;
  std::atomic<uint64_t> pagesetCompressedBytes_ = 0;
  std::atomic<uint64_t> kernelBytes_ = 0;
  std::atomic<uint64_t> kernelLimit_ = 0;

  // Both under the charge lock in account.cpp, which every change of a pageset's account takes.
  bool open_ = true;
  boost::intrusive::list<ChargedPageset, boost::intrusive::base_hook<ChargeHook>> pagesets_;
};

// Pages of pagesets no account pays for: chargeable pagesets whose account closed with no surviving
// mapping or open lender to move to. Reported system-wide, since no process's figures include them.
uint64_t unattributedPagesetPages();

// The kernel memory limit a new account starts with: a sixteenth of the machine's memory, and no
// less than 16 MB. Generous for any one program, but a bound on one taking the kernel's memory.
uint64_t defaultKernelLimit();

// Kernel memory charged to one account for one thing: a queued message, a binding, an object.
// Released when this is destroyed, so it lives inside what it pays for. The account is referenced,
// so a charge outliving its process's exit still releases correctly.
class KernelCharge {
public:
  KernelCharge() = default;
  KernelCharge(const KernelCharge &) = delete;
  KernelCharge &operator=(const KernelCharge &) = delete;
  KernelCharge(KernelCharge &&other) noexcept;
  KernelCharge &operator=(KernelCharge &&other) noexcept;
  ~KernelCharge() { release(); }

  // Charges `bytes` more to `account`, which must be the one already charged if any. Returns false,
  // changing nothing, if that would pass the account's limit. A null account charges nothing and
  // succeeds, for things the kernel creates for itself.
  bool take(MemoryAccount *account, uint64_t bytes);

  // Moves the whole charge to `to`, or releases it if null, without checking the limit.
  void moveTo(MemoryAccount *to);

  // Adds `bytes` to the account already charged, without checking the limit, for something that
  // grew in a way that should not be refused. Does nothing if nothing is charged.
  void grow(uint64_t bytes);

  // Removes `bytes` of the charge, for something that shrank.
  void shrink(uint64_t bytes);

  void release();

  MemoryAccount *account() const { return account_.get(); }
  uint64_t bytes() const { return bytes_; }

private:
  MemoryAccountRef account_;
  uint64_t bytes_ = 0;
};
} // namespace desktop::kernel
