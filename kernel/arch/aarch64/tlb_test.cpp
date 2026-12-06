/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ASID allocation test
 *   Desktop Kernel Core Component
 **********************************************************/
// <arch/tlb.h> on the build machine. A running system with 16-bit ASIDs needs 65535 address spaces
// before it rolls over, so here threads stand for processors, with few enough ASIDs to roll over
// constantly, and a model of each one's TLB says whether any translation used was another address
// space's or older than an invalidation that had finished.
#include <arch/tlb.h>

#include <cstdio>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace desktop::kernel {
namespace {

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// One address space after another on one processor.
void oneProcessor() {
  auto allocator = std::make_unique<AsidAllocator>();
  allocator->limit(3);
  ProcessorTags self;
  auto processor = [&](unsigned) -> ProcessorTags & { return self; };

  TranslationTag tags[4] = {TranslationTag(false), TranslationTag(false), TranslationTag(false),
                            TranslationTag(false)};

  check("nothing is loaded without an ASID", !allocator->reload(tags[0], self));
  auto first = allocator->assign(tags[0], self, processor, 1);
  auto second = allocator->assign(tags[1], self, processor, 1);
  check("two address spaces have two ASIDs",
        AsidAllocator::asid(first.context) != AsidAllocator::asid(second.context));
  check("neither is the system's",
        AsidAllocator::asid(first.context) && AsidAllocator::asid(second.context));
  check("a first ASID needs no invalidation", !first.flush && !second.flush);
  check("an address space keeps its ASID", allocator->reload(tags[0], self) == first.context);

  // The third takes the last, and the fourth rolls over while the third is running.
  auto third = allocator->assign(tags[2], self, processor, 1);
  auto fourth = allocator->assign(tags[3], self, processor, 1);
  check("running out rolls over", allocator->rollovers() == 1);
  check("a rollover invalidates", fourth.flush);
  check("the running address space's ASID is not given away",
        AsidAllocator::asid(fourth.context) != AsidAllocator::asid(third.context));
  check("an ASID of an earlier generation is not loaded", !allocator->reload(tags[0], self));

  auto again = allocator->assign(tags[2], self, processor, 1);
  check("the address space running at the rollover keeps its ASID",
        AsidAllocator::asid(again.context) == AsidAllocator::asid(third.context));
  check("one rollover invalidates once", !again.flush);
}

constexpr unsigned kProcessors = 4;
constexpr unsigned kSpaces = 12;
constexpr unsigned kAsids = 7;
constexpr unsigned kSteps = 300000;

// An address space of one page. `entry` is its page table entry, as a count of the times it has
// changed, and `invalidated` the last change whose invalidation has finished.
struct Space {
  TranslationTag tag{false};
  std::atomic<uint64_t> entry{1};
  std::atomic<uint64_t> invalidated{1};
  std::atomic<unsigned> users{0};
  std::mutex region;
};

struct Cached {
  const Space *space = nullptr;
  uint64_t entry = 0;
};

struct Processor {
  ProcessorTags tags;

  // TTBR0.
  Space *space = nullptr;
  unsigned asid = 0;

  // The TLB. The lock makes a walk and the entry it fills one step, as a TLBI sees them.
  std::mutex lock;
  Cached tlb[kAsids + 1];

  // Uses the page, or only fills the TLB as a processor may at any moment through what TTBR0 holds.
  Cached translate() {
    std::lock_guard guard(lock);
    auto &cached = tlb[asid];
    if (!cached.space) {
      cached = {space, space->entry.load(std::memory_order_seq_cst)};
    }
    return cached;
  }
};

class Machine {
public:
  Machine() {
    allocator_->limit(kAsids);
    for (auto &slot : slots_) {
      slot.space = create();
    }
  }

  bool run() {
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < kProcessors; ++i) {
      threads.emplace_back([this, i] { work(i); });
    }
    for (auto &thread : threads) {
      thread.join();
    }
    std::printf("%llu rollovers, %u foreign and %u stale translations used\n",
                static_cast<unsigned long long>(allocator_->rollovers()), foreign_.load(),
                stale_.load());
    return !foreign_ && !stale_ && (allocator_->rollovers() > 100);
  }

private:
  struct Slot {
    std::mutex lock;
    Space *space = nullptr;
  };

  // Never freed, so an address space's identity is its address.
  Space *create() {
    std::lock_guard guard(createdLock_);
    created_.push_back(std::make_unique<Space>());
    return created_.back().get();
  }

  // switchAddressSpace.
  void load(Processor &self, Space &space) {
    auto context = allocator_->reload(space.tag, self.tags);
    if (!context) {
      AsidAllocator::Assigned assigned;
      {
        std::lock_guard guard(allocatorLock_);
        assigned = allocator_->assign(
            space.tag, self.tags,
            [this](unsigned i) -> ProcessorTags & { return processors_[i].tags; }, kProcessors);
      }
      std::atomic_thread_fence(std::memory_order_seq_cst);
      if (assigned.flush) {
        std::lock_guard guard(self.lock);
        std::fill(std::begin(self.tlb), std::end(self.tlb), Cached{});
      }
      context = assigned.context;
    }

    // Until TTBR0 is written, through the address space being left.
    if (self.space) {
      (void)self.translate();
    }

    auto *previous = self.space;
    self.space = &space;
    self.asid = AsidAllocator::asid(context);
    if (previous) {
      previous->users.fetch_sub(1, std::memory_order_seq_cst);
    }
  }

  // Changes the entry, then invalidateUserTlb.
  void change(Space &space) {
    std::lock_guard region(space.region);
    auto entry = space.entry.fetch_add(1, std::memory_order_seq_cst) + 1;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (auto context = space.tag.context.load(std::memory_order_seq_cst)) {
      for (auto &processor : processors_) {
        std::lock_guard guard(processor.lock);
        processor.tlb[AsidAllocator::asid(context)] = {};
      }
    }
    space.invalidated.store(entry, std::memory_order_seq_cst);
  }

  void work(unsigned number) {
    auto &self = processors_[number];
    std::minstd_rand random(number + 1);

    for (unsigned step = 0; step < kSteps; ++step) {
      auto &slot = slots_[random() % kSpaces];
      switch (random() % 8) {
      case 0: {
        // The process ends, if no processor has it loaded, and another takes its place.
        std::lock_guard guard(slot.lock);
        if (!slot.space->users.load(std::memory_order_seq_cst)) {
          slot.space = create();
        }
        break;
      }

      case 1:
      case 2: {
        std::unique_lock guard(slot.lock);
        auto *space = slot.space;
        space->users.fetch_add(1, std::memory_order_seq_cst);
        guard.unlock();
        change(*space);
        space->users.fetch_sub(1, std::memory_order_seq_cst);
        break;
      }

      case 3:
      case 4:
      case 5: {
        std::unique_lock guard(slot.lock);
        auto *space = slot.space;
        if (space == self.space) {
          break;
        }
        space->users.fetch_add(1, std::memory_order_seq_cst);
        guard.unlock();
        load(self, *space);
        break;
      }

      default:
        break;
      }

      if (self.space) {
        auto least = self.space->invalidated.load(std::memory_order_seq_cst);
        auto used = self.translate();
        foreign_ += (used.space != self.space);
        stale_ += (used.space == self.space) && (used.entry < least);
      }
    }
  }

  std::unique_ptr<AsidAllocator> allocator_ = std::make_unique<AsidAllocator>();
  std::mutex allocatorLock_;
  Processor processors_[kProcessors];
  Slot slots_[kSpaces];
  std::mutex createdLock_;
  std::vector<std::unique_ptr<Space>> created_;
  std::atomic<unsigned> foreign_{0};
  std::atomic<unsigned> stale_{0};
};
} // namespace
} // namespace desktop::kernel

int main() {
  using namespace desktop::kernel;

  oneProcessor();
  auto machine = std::make_unique<Machine>();
  check("no translation used was foreign or stale", machine->run());
  std::printf("%s\n", failures ? "ASID allocation failed" : "ASID allocation passed");
  return failures ? 1 : 0;
}
