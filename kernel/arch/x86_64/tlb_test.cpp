/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCID allocation test
 *   Desktop Kernel Core Component
 **********************************************************/
// <arch/tlb.h> on the build machine, since QEMU emulates no PCIDs. Threads stand for processors,
// and a model of each one's TLB says whether any translation used was another address space's or
// older than an invalidation that had finished.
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

void oneProcessor() {
  ProcessorTags tags;
  auto untagged = tags.load(7, 1);
  check("without PCIDs, PCID zero", !untagged.pcid && !untagged.keep);
  check("without PCIDs, nothing is kept", !tags.load(7, 1).keep);

  tags = {};
  tags.enable(4);
  check("the system's is PCID zero", tags.load(0, 1).pcid == 0);
  auto first = tags.load(1, 1);
  check("a first load keeps nothing", first.pcid && !first.keep);
  tags.load(2, 1);
  check("the system's translations are kept", tags.load(0, 1).keep);
  auto again = tags.load(1, 1);
  check("an address space's translations are kept", again.keep && (again.pcid == first.pcid));

  tags.load(2, 1);
  check("an invalidation while another ran keeps nothing", !tags.load(1, 2).keep);
  check("the invalidation is then caught up with",
        tags.behind(2) == ProcessorTags::CatchUp::kNothing);
  check("the next needs its pages", tags.behind(3) == ProcessorTags::CatchUp::kPages);
  check("one after a missed one needs everything",
        tags.behind(4) == ProcessorTags::CatchUp::kEverything);
  tags.caughtUp(4);
  tags.load(2, 1);
  check("caught up, its translations are kept", tags.load(1, 4).keep);

  // PCIDs 1 to 3 are in use, 2's least recently.
  tags.load(3, 1);
  tags.load(1, 4);
  auto second = tags.load(4, 1);
  check("the least recent is replaced",
        !second.keep && tags.load(1, 4).keep && tags.load(3, 1).keep);
  check("the replaced one is forgotten", !tags.load(2, 1).keep);

  tags.load(0, 1);
  tags.load(1, 4);
  tags.forget();
  check("after losing power, an invalidation needs everything",
        tags.behind(5) == ProcessorTags::CatchUp::kEverything);
  check("after losing power, nothing is kept", !tags.load(0, 1).keep && !tags.load(1, 4).keep);
  check("then translations are kept again", tags.load(0, 1).keep && tags.load(1, 4).keep);
}

constexpr unsigned kProcessors = 4;
constexpr unsigned kSpaces = 8;
constexpr unsigned kPages = 3;
constexpr unsigned kSteps = 200000;

struct Space {
  TranslationTag tag{false};
  std::atomic<uint64_t> entries[kPages];
  std::atomic<uint64_t> invalidated[kPages];
  std::atomic<unsigned> users{0};
  std::mutex region;
};

struct Cached {
  const Space *space = nullptr;
  uint64_t entry = 0;
};

// What invalidateUserTlb sends: a page, or kPages for everything.
struct Request {
  Space *space;
  uint64_t generation;
  unsigned page;
  std::atomic<unsigned> outstanding;
};

// Only its own thread touches a processor's TLB, as only a processor touches its own.
struct Processor {
  ProcessorTags tags;
  std::atomic<Space *> published{nullptr};
  std::atomic<Request *> requests[kProcessors] = {};

  // cr3.
  Space *space = nullptr;
  unsigned pcid = 0;

  Cached tlb[ProcessorTags::kMostTags][kPages];

  Cached translate(unsigned page) {
    auto &cached = tlb[pcid][page];
    if (!cached.space) {
      cached = {space, space->entries[page].load(std::memory_order_seq_cst)};
    }
    return cached;
  }

  void drop(unsigned tag) { std::fill(std::begin(tlb[tag]), std::end(tlb[tag]), Cached{}); }
};

class Machine {
public:
  explicit Machine(unsigned tags) {
    for (auto &processor : processors_) {
      processor.tags.enable(tags);
    }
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
    std::printf("%u loads kept translations, %u foreign and %u stale translations used\n",
                kept_.load(), foreign_.load(), stale_.load());
    return !foreign_ && !stale_;
  }

  unsigned kept() const { return kept_; }

private:
  struct Slot {
    std::mutex lock;
    Space *space = nullptr;
  };

  Space *create() {
    std::lock_guard guard(createdLock_);
    created_.push_back(std::make_unique<Space>());
    return created_.back().get();
  }

  // The interprocessor interrupt.
  void service(Processor &self) {
    for (auto &pending : self.requests) {
      auto *request = pending.exchange(nullptr, std::memory_order_seq_cst);
      if (!request) {
        continue;
      }

      if (self.published.load(std::memory_order_relaxed) == request->space) {
        auto behind = self.tags.behind(request->generation);
        if ((behind == ProcessorTags::CatchUp::kPages) && (request->page < kPages)) {
          self.tlb[self.pcid][request->page] = {};
          self.tags.caughtUp(request->generation);
        } else if (behind != ProcessorTags::CatchUp::kNothing) {
          auto latest = request->space->tag.generation.load(std::memory_order_seq_cst);
          self.drop(self.pcid);
          self.tags.caughtUp(latest);
        }
      }
      request->outstanding.fetch_sub(1, std::memory_order_seq_cst);
    }
  }

  // Once around a wait for another processor. Yields, since the threads may outnumber the build
  // machine's idle processors, and the one waited for may not be running.
  void wait(Processor &self) {
    service(self);
    std::this_thread::yield();
  }

  // switchAddressSpace. Services no interrupts, as that has them off.
  void load(Processor &self, Space &space) {
    self.published.exchange(&space, std::memory_order_seq_cst);
    auto choice =
        self.tags.load(space.tag.id, space.tag.generation.load(std::memory_order_seq_cst));

    // Until cr3 is written, through the address space being left.
    if (self.space) {
      for (unsigned page = 0; page < kPages; ++page) {
        (void)self.translate(page);
      }
    }

    auto *previous = self.space;
    if (!choice.keep) {
      self.drop(choice.pcid);
    }
    self.space = &space;
    self.pcid = choice.pcid;
    kept_ += choice.keep;
    if (previous) {
      previous->users.fetch_sub(1, std::memory_order_seq_cst);
    }
  }

  // Changes an entry, then invalidateUserTlb.
  void change(unsigned number, Space &space, unsigned page, bool everything) {
    auto &self = processors_[number];
    while (!space.region.try_lock()) {
      wait(self);
    }

    auto entry = space.entries[page].fetch_add(1, std::memory_order_seq_cst) + 1;
    Request request{&space, space.tag.generation.fetch_add(1, std::memory_order_seq_cst) + 1,
                    everything ? kPages : page, 0};
    for (auto &processor : processors_) {
      if (processor.published.load(std::memory_order_seq_cst) == &space) {
        request.outstanding.fetch_add(1, std::memory_order_seq_cst);
        processor.requests[number].store(&request, std::memory_order_seq_cst);
      }
    }
    while (request.outstanding.load(std::memory_order_seq_cst)) {
      wait(self);
    }

    space.invalidated[page].store(entry, std::memory_order_seq_cst);
    space.region.unlock();
  }

  void work(unsigned number) {
    auto &self = processors_[number];
    std::minstd_rand random(number + 1);

    for (unsigned step = 0; step < kSteps; ++step) {
      auto &slot = slots_[random() % kSpaces];
      switch (random() % 8) {
      case 0: {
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
        change(number, *space, random() % kPages, !(random() % 8));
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
        auto page = random() % kPages;
        auto least = self.space->invalidated[page].load(std::memory_order_seq_cst);
        auto used = self.translate(page);
        foreign_ += (used.space != self.space);
        stale_ += (used.space == self.space) && (used.entry < least);
      }
      service(self);
    }

    // The others may still be waiting on this one.
    running_.fetch_sub(1, std::memory_order_seq_cst);
    while (running_.load(std::memory_order_seq_cst)) {
      wait(self);
    }
  }

  Processor processors_[kProcessors];
  Slot slots_[kSpaces];
  std::mutex createdLock_;
  std::vector<std::unique_ptr<Space>> created_;
  std::atomic<unsigned> running_{kProcessors};
  std::atomic<unsigned> kept_{0};
  std::atomic<unsigned> foreign_{0};
  std::atomic<unsigned> stale_{0};
};
} // namespace
} // namespace desktop::kernel

int main() {
  using namespace desktop::kernel;

  oneProcessor();
  for (auto tags : {0u, 4u, ProcessorTags::kMostTags}) {
    auto machine = std::make_unique<Machine>(tags);
    check("no translation used was foreign or stale", machine->run());
    check("translations are kept only with PCIDs", (machine->kept() != 0) == (tags != 0));
  }
  std::printf("%s\n", failures ? "PCID allocation failed" : "PCID allocation passed");
  return failures ? 1 : 0;
}
