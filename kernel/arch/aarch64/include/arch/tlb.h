/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Address space tags
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <utility>

// Which address space each ASID belongs to. Only the bookkeeping is here, so that it can be tested
// on the build machine (tlb_test.cpp); paging.cpp loads TTBR0 and invalidates. See
// kernel/memory/memory.md#address-space-tags.

namespace desktop::kernel {

// An address space's ASID.
struct TranslationTag {
  explicit TranslationTag(bool system) : system(system) {}

  // The system address space always has ASID zero, which no other is given.
  const bool system;

  // The ASID in the low 16 bits and the generation it was given in above them, so that both change
  // in one store. Zero until the address space is first loaded, and always for the system's.
  std::atomic<uint64_t> context{0};
};

// One processor's part in giving out ASIDs. `reserved` and `flush` belong to the allocator's lock.
struct ProcessorTags {
  // The context this processor last loaded, or zero once a rollover has noted it. It stays while
  // the processor runs the system address space, which needs no ASID.
  std::atomic<uint64_t> active{0};

  // The context the last rollover found this processor using. Its ASID is given to no other address
  // space, since the processor may still be running it.
  uint64_t reserved = 0;

  // Whether a rollover has happened since this processor last invalidated its TLB, which it must do
  // before loading an ASID the rollover may have given to another address space.
  bool flush = false;
};

// Gives address spaces ASIDs, which are the machine's rather than one processor's because TLBI
// reaches every processor by ASID. An address space keeps its ASID until they run out. A rollover
// then starts a new generation: every ASID is free again but those processors are using, every
// address space needs a new one when it is next loaded, and every processor invalidates its TLB
// before loading one.
class AsidAllocator {
public:
  static constexpr unsigned kAsidBits = 16;

  static constexpr unsigned asid(uint64_t context) {
    return static_cast<unsigned>(context & (kGeneration - 1));
  }

  struct Assigned {
    uint64_t context;

    // Whether this processor must invalidate its whole TLB before loading the context.
    bool flush;
  };

  // Gives out ASIDs up to `most`, or one more than there are processors if that is greater: a
  // rollover can leave each processor holding one, and there must be another to give.
  void limit(unsigned most) { most_ = std::min(most, kAsids - 1); }

  // The context to load if the address space's is of this generation and no rollover intervenes, or
  // zero if assign must be called. Needs no lock: a rollover takes `active` in one exchange, so it
  // either sees this context there and reserves it, or leaves a zero the exchange here fails on.
  uint64_t reload(const TranslationTag &tag, ProcessorTags &self) const {
    auto context = tag.context.load(std::memory_order_acquire);
    auto active = self.active.load(std::memory_order_relaxed);
    if (!active || !current(context) ||
        !self.active.compare_exchange_strong(active, context, std::memory_order_acq_rel)) {
      return 0;
    }
    return context;
  }

  // The context to load, giving the address space an ASID if it needs one. `processor(i)` is
  // processor i's ProcessorTags, for `count` processors. The caller holds the allocator's lock.
  template <typename Processor>
  Assigned assign(TranslationTag &tag, ProcessorTags &self, Processor processor, unsigned count) {
    auto context = tag.context.load(std::memory_order_relaxed);
    if (!current(context)) {
      context = allocate(context, processor, count);
      tag.context.store(context, std::memory_order_seq_cst);
    }

    self.active.store(context, std::memory_order_release);
    return {context, std::exchange(self.flush, false)};
  }

  uint64_t rollovers() const {
    return (generation_.load(std::memory_order_relaxed) / kGeneration) - 1;
  }

private:
  static constexpr uint64_t kGeneration = uint64_t{1} << kAsidBits;
  static constexpr unsigned kAsids = 1u << kAsidBits;

  bool current(uint64_t context) const {
    return (context / kGeneration) == (generation_.load(std::memory_order_acquire) / kGeneration);
  }

  bool take(unsigned asid) {
    auto bit = uint64_t{1} << (asid % 64);
    auto taken = (used_[asid / 64] & bit) != 0;
    used_[asid / 64] |= bit;
    return !taken;
  }

  // The first free ASID in [from, most], taken, or zero.
  unsigned takeFree(unsigned from, unsigned most) {
    for (auto asid = from; asid <= most;) {
      auto free = ~used_[asid / 64] >> (asid % 64);
      if (!free) {
        asid = (asid / 64 + 1) * 64;
        continue;
      }

      asid += static_cast<unsigned>(__builtin_ctzll(free));
      if (asid > most) {
        break;
      }
      take(asid);
      return asid;
    }
    return 0;
  }

  template <typename Processor>
  uint64_t allocate(uint64_t context, Processor processor, unsigned count) {
    auto most = std::min(std::max(most_, count + 1), kAsids - 1);

    if (context) {
      auto renewed = generation_.load(std::memory_order_relaxed) | asid(context);

      // A processor was running it at the rollover and may be still, so it keeps its ASID. Every
      // processor reserving it is brought to this generation, or the next rollover's reservations
      // would not match.
      auto reserved = false;
      for (unsigned i = 0; i < count; ++i) {
        if (processor(i).reserved == context) {
          processor(i).reserved = renewed;
          reserved = true;
        }
      }
      if (reserved) {
        return renewed;
      }

      // Its old number, if nothing has taken it since. Nothing is saved by this but the search.
      if ((asid(context) <= most) && take(asid(context))) {
        return renewed;
      }
    }

    auto found = takeFree(next_, most);
    if (!found) {
      rollOver(processor, count);
      found = takeFree(1, most);
    }
    next_ = found + 1;
    return generation_.load(std::memory_order_relaxed) | found;
  }

  template <typename Processor> void rollOver(Processor processor, unsigned count) {
    generation_.fetch_add(kGeneration, std::memory_order_seq_cst);
    std::fill(std::begin(used_), std::end(used_), 0);

    for (unsigned i = 0; i < count; ++i) {
      auto &tags = processor(i);

      // Zero if it has loaded nothing since the last rollover, so is still using what that
      // reserved.
      auto context = tags.active.exchange(0, std::memory_order_acq_rel);
      if (!context) {
        context = tags.reserved;
      }

      take(asid(context));
      tags.reserved = context;
      tags.flush = true;
    }
  }

  std::atomic<uint64_t> generation_{kGeneration};
  unsigned most_ = kAsids - 1;
  unsigned next_ = 1;
  uint64_t used_[kAsids / 64] = {};
};
} // namespace desktop::kernel
