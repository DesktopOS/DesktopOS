/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The clock page
 *   Desktop Kernel Core Component
 **********************************************************/
#include <atomic>
#include <kernel/clockpage.h>
#include <kernel/counter_rate.h>
#include <kernel/memory.h>
#include <kernel/pageset.h>
#include <kernel/processor.h>
#include <kernel/spinlock.h>

// The page programs read the clocks from without a system call: see ClockPage in
// common-include/base/system/time.h and kernel/time.md.
namespace desktop::kernel {
namespace {

// The rate's conversions, at compile time: a whole rate reads its multiples exactly, a fractional
// one keeps its fraction, as QEMU's 62.5 MHz counter does over a day, and the counts for a time are
// the fewest that take it.
static_assert(CounterRate(24000000).microseconds(24 * 1000000) == 1000000);
static_assert(CounterRate(24000000).microseconds(24 * 1000000 - 1) == 999999);
static_assert(CounterRate(62500000).microseconds(62500000 * uint64_t{86400}) == 86400000000);
static_assert(CounterRate(2096061000).microseconds(2096061000 * uint64_t{86400}) == 86400000000);
static_assert(CounterRate(62500000).counts(1) == 63);
static_assert(CounterRate(62500000).microseconds(63) == 1);
static_assert(CounterRate(62500000).microseconds(62) == 0);
static_assert(CounterRate(2096061000).microseconds(CounterRate(2096061000).counts(86400000001)) ==
              86400000001);
static_assert(CounterRate(2096061000)
                  .microseconds(CounterRate(2096061000).counts(86400000001) - 1) == 86400000000);
static_assert(CounterRate().microseconds(1000) == 0);

// Made by the first program to ask, and kept: every program maps the one page.
PagesetRef Page;
std::atomic<ClockPage *> Published{nullptr};

// Held from reading the figures until they are written, so that of two changes the page ends with
// the later, and while the page is published, so that no change falls between its first figures and
// that.
Spinlock Writing{"clock page"};

// A seqlock's writer: the sequence odd while the figures change, and even, one more, once they
// have. The caller holds Writing.
void write(ClockPage &page) {
  ClockPage figures{};
  clockFigures(figures);

  auto sequence = __atomic_load_n(&page.sequence, __ATOMIC_RELAXED);
  __atomic_store_n(&page.sequence, sequence + 1, __ATOMIC_RELAXED);
  std::atomic_thread_fence(std::memory_order_release);
  __atomic_store_n(&page.source, figures.source, __ATOMIC_RELAXED);
  __atomic_store_n(&page.frequency, figures.frequency, __ATOMIC_RELAXED);
  __atomic_store_n(&page.multiplier, figures.multiplier, __ATOMIC_RELAXED);
  __atomic_store_n(&page.counterOffset, figures.counterOffset, __ATOMIC_RELAXED);
  __atomic_store_n(&page.realtimeOffset, figures.realtimeOffset, __ATOMIC_RELAXED);
  __atomic_store_n(&page.sequence, sequence + 2, __ATOMIC_RELEASE);
}
} // namespace

void clockPageChanged() {
  Spinlock::Region lock(Writing);
  if (auto *page = Published.load(std::memory_order_acquire)) {
    write(*page);
  }
}

PagesetRef clockPage() {
  if (Published.load(std::memory_order_acquire)) {
    return Page;
  }

  // Made outside any lock, since making a pageset allocates; a program that loses the race to
  // another drops its own.
  auto made = Pageset::createContiguous(kPageSize, kNoAddressLimit);
  auto *page = static_cast<ClockPage *>(physicalAddressToVirtual(made->address()));
  *page = {};

  Spinlock::Region lock(Writing);
  if (!Published.load(std::memory_order_relaxed)) {
    write(*page);
    Page = made;
    Published.store(page, std::memory_order_release);
  }
  return Page;
}
} // namespace desktop::kernel
