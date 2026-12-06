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

// Which of a processor's translations belong to which address space, and which of those are out of
// date. Only the bookkeeping is here, so that it can be tested on the build machine (tlb_test.cpp);
// paging.cpp loads cr3 and invalidates. See kernel/memory/memory.md#address-space-tags.

namespace desktop::kernel {

// What identifies an address space to every processor's ProcessorTags.
struct TranslationTag {
  explicit TranslationTag(bool system) : id(system ? 0 : (LastId.fetch_add(1) + 1)) {}

  // Never reused, unlike the root's address, so a processor that still holds a destroyed address
  // space's translations cannot take them for a new one's. Zero is the system's.
  const uint64_t id;

  // Counts the invalidations made of this address space. Incremented after the entries change and
  // before choosing the processors to interrupt, so a processor that is not interrupted reads the
  // new count when it next loads the address space.
  std::atomic<uint64_t> generation{1};

private:
  static inline std::atomic<uint64_t> LastId{0};
};

// One processor's process-context identifiers (PCIDs): the address space each was last given to,
// and the last generation whose invalidations its translations reflect. Only that processor uses
// this, with interrupts off or from the interprocessor interrupt, so that loading an address space
// and catching up with an invalidation never overlap.
class ProcessorTags {
public:
  // Includes zero, which is the system address space's and never given to another. Enough for the
  // processes that take turns on one processor, and few enough to search at every switch.
  static constexpr unsigned kMostTags = 16;

  // What to load cr3 with: the PCID, and whether the translations under it may be kept.
  struct Load {
    unsigned pcid;
    bool keep;
  };

  // What a processor running an address space must drop for an invalidation.
  enum class CatchUp { kNothing, kPages, kEverything };

  // Uses `count` PCIDs. Until this is called, or if it is with fewer than two, every address space
  // is loaded with PCID zero and keeps nothing, which is all a processor without PCIDs can do.
  void enable(unsigned count) { count_ = std::min(count, kMostTags); }

  // Chooses how to load an address space. `generation` is its count, read after this processor
  // published that it is loading it.
  Load load(uint64_t id, uint64_t generation) {
    if (count_ < 2) {
      loaded_ = 0;
      generations_[0] = generation;
      return {0, false};
    }

    unsigned pcid = 0;
    while ((pcid < count_) && (ids_[pcid] != id)) {
      ++pcid;
    }

    auto keep = (pcid < count_) && (generations_[pcid] == generation);
    if (pcid == count_) {
      // The one loaded longest ago, which is never the system's.
      pcid = static_cast<unsigned>(std::min_element(used_ + 1, used_ + count_) - used_);
      ids_[pcid] = id;
    }

    generations_[pcid] = generation;
    used_[pcid] = ++clock_;
    loaded_ = pcid;
    return {pcid, keep};
  }

  // What the loaded address space's translations lack of the invalidation that made `generation`.
  // Its own pages are enough only if they reflect every one before it.
  CatchUp behind(uint64_t generation) const {
    auto seen = generations_[loaded_];
    if (seen >= generation) {
      return CatchUp::kNothing;
    }
    return (seen + 1 == generation) ? CatchUp::kPages : CatchUp::kEverything;
  }

  // Records that the loaded address space's translations now reflect every invalidation up to
  // `generation`.
  void caughtUp(uint64_t generation) { generations_[loaded_] = generation; }

  // Forgets what every PCID's translations reflect, so that each is next loaded keeping none. For a
  // processor that has lost its power, and cached others under PCID zero since it got it back.
  void forget() { std::fill(generations_, generations_ + kMostTags, 0); }

private:
  unsigned count_ = 0;
  unsigned loaded_ = 0;
  uint64_t clock_ = 0;
  uint64_t ids_[kMostTags] = {};
  uint64_t generations_[kMostTags] = {};
  uint64_t used_[kMostTags] = {};
};
} // namespace desktop::kernel
