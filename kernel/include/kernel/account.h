/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// What one process pays for beyond the pages its address space owns: the pagesets charged to it.
// See "Pageset charges" in kernel/memory/memory.md.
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

  // Ends the account when its process exits. No charge is accepted afterwards, and each pageset
  // still charged here moves to the account of its oldest surviving mapping, or to none. Safe to
  // call more than once.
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

  // Both under the charge lock in account.cpp, which every change of a pageset's account takes.
  bool open_ = true;
  boost::intrusive::list<ChargedPageset, boost::intrusive::base_hook<ChargeHook>> pagesets_;
};

// Pages of pagesets no account pays for: chargeable pagesets whose account closed with no surviving
// mapping to move to. Reported system-wide, since no process's figures include them.
uint64_t unattributedPagesetPages();
} // namespace desktop::kernel
