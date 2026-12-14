/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   One file's published length
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/pageset.h>
#include <base/vmar.h>
#include <new>
#include <stdint.h>
#include <vector>

namespace desktop::filesystem {

// A file's length, modification time and allocated size, which its file system publishes in a page
// of their own that every description of the file maps read-only (File.map's `state` in
// services/filesystem.capnp). A description reads them there rather than asking with File.info, so
// a read notices at once that another description shortened the file, and fstat sends no message.
// See services/files.md#libc-descriptors-and-concurrency.
//
// A sequence lock: the file system, the only writer, makes the sequence odd, writes, and makes it
// even again, and a reader that saw it odd or changed reads again. The fields are atomics so a
// reader racing the writer reads a stale value rather than undefined behavior.
//
// `pending` is how many ranges writes hold (ShownLength), any of which a writer may since have
// reported stored without the file system having looked yet, so the length can be behind what is
// there to read. A description wanting more than the length while any is pending asks with
// File.info, which looks first.
struct FileState {
  std::atomic<uint64_t> sequence{0};
  std::atomic<uint64_t> size{0};
  std::atomic<uint64_t> modified{0};
  std::atomic<uint64_t> pending{0};

  // Bytes of the volume the file takes (DirectoryEntry.allocated).
  std::atomic<uint64_t> allocated{0};

  // The writer's side. One writer: the file system serves each file from one thread.
  void publish(uint64_t newSize, uint64_t newModified, uint64_t newPending, uint64_t newAllocated) {
    auto at = sequence.load(std::memory_order_relaxed);
    sequence.store(at + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    size.store(newSize, std::memory_order_relaxed);
    modified.store(newModified, std::memory_order_relaxed);
    pending.store(newPending, std::memory_order_relaxed);
    allocated.store(newAllocated, std::memory_order_relaxed);
    sequence.store(at + 2, std::memory_order_release);
  }

  // The reader's side: a size, time, pending count and allocated size published together.
  void read(uint64_t &readSize, uint64_t &readModified, uint64_t &readPending,
            uint64_t &readAllocated) const {
    for (;;) {
      auto before = sequence.load(std::memory_order_acquire);
      if (before & 1) {
        continue;
      }
      readSize = size.load(std::memory_order_relaxed);
      readModified = modified.load(std::memory_order_relaxed);
      readPending = pending.load(std::memory_order_relaxed);
      readAllocated = allocated.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (sequence.load(std::memory_order_relaxed) == before) {
        return;
      }
    }
  }
};

// How much of a file's length its descriptions are shown while writes that grew it are still
// storing. File.allocate with `store` holds the range a write fills, and the writer reports it
// stored once the bytes are there: in its channel's StoredReports page, which settle() reads, or
// with File.stored, which confirm() takes. The length shown stops where the first range still held
// starts, so no reader reaches a byte before it is stored. See File.allocate in
// services/filesystem.capnp.
//
// Each call takes the file's length, which the file system keeps, and returns or applies what is
// shown of it: never more than the length, and the whole length when nothing is held.
class ShownLength {
public:
  // What is shown of a file `size` long.
  uint64_t of(uint64_t size) {
    auto lowest = size;
    for (const auto &held : held_) {
      lowest = (held.start < lowest) ? held.start : lowest;
    }

    // A range held from inside what is already shown shows no less.
    auto kept = (shown_ < size) ? shown_ : size;
    shown_ = (lowest > kept) ? lowest : kept;
    return shown_;
  }

  // Holds [start, end) for `owner`, the File channel storing into it, if it reaches past what is
  // shown. Whether it was held, which the owner then confirms. `reported` is the word in the
  // owner's StoredReports page that reaches `generation` once it has stored the range, or null for
  // a range only File.stored confirms.
  bool hold(uint64_t start, uint64_t end, const void *owner, uint64_t size,
            const std::atomic<uint64_t> *reported = nullptr, uint64_t generation = 0) {
    if (end <= of(size)) {
      return false;
    }
    held_.push_back(Held{start, end, owner, generation ? reported : nullptr, generation});
    return true;
  }

  // Confirms a range `owner` held, or with `end` zero every range it holds. Whether any was, which
  // changes the pending count published.
  bool confirm(uint64_t start, uint64_t end, const void *owner) {
    return std::erase_if(held_, [&](const Held &held) {
             return (held.owner == owner) && (!end || ((held.start == start) && (held.end == end)));
           }) != 0;
  }

  // Confirms every range whose owner has reported it stored. Whether any was. Acquiring the word
  // orders the owner's stores into the range before what the file system then shows.
  bool settle() {
    return std::erase_if(held_, [](const Held &held) {
             return held.reported &&
                    (held.reported->load(std::memory_order_acquire) >= held.generation);
           }) != 0;
  }

  // How many ranges are held, which FileState publishes as `pending`.
  uint64_t held() const { return held_.size(); }

  // Forgets every range held, for a length set outright: the whole of it is shown.
  void clear() { held_.clear(); }

private:
  struct Held {
    uint64_t start;
    uint64_t end;
    const void *owner;
    const std::atomic<uint64_t> *reported;
    uint64_t generation;
  };

  uint64_t shown_ = 0;
  std::vector<Held> held_;
};

// Where a File channel's writer reports that the ranges File.allocate held for it are stored, so
// that a write costs one call rather than also a File.stored: a page of the channel's own holding
// one word, the generation of the last range the writer stored, which it moves forward. The file
// system makes the page with the channel's first held range, hands it to the writer once, and
// reads the word whenever it shows the file's length (ShownLength::settle). See File.allocate in
// services/filesystem.capnp.
//
// The writer can store any number there. That confirms only its own ranges, at worst before it has
// stored them, which closing its channel does too.
class StoredReports {
public:
  // The generation of a range just held, made with the page if there is none yet. Zero if the page
  // could not be made, and the range is then confirmed by File.stored alone.
  uint64_t next() {
    if (!word_) {
      try {
        auto pages = base::Pageset::create(kPage);
        pages.alloc(0, kPage);
        auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPage);
        auto at = mapping.map(pages, kPage, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                              0, mapping.start());
        pages_ = std::move(pages);
        mapping_ = std::move(mapping);
        word_ = new (reinterpret_cast<void *>(at)) std::atomic<uint64_t>(0);
      } catch (...) {
        return 0;
      }
    }
    return ++generation_;
  }

  const std::atomic<uint64_t> *word() const { return word_; }

  // The writer's handle, the first time there is a page and not again: it keeps the one it was
  // given for as long as it has the channel.
  base::Pageset handOut() {
    if (!word_ || handed_) {
      return {};
    }
    handed_ = true;
    return pages_.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                            PagesetRights::kRead | PagesetRights::kWrite);
  }

  static constexpr size_t kPage = 4096;

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  std::atomic<uint64_t> *word_ = nullptr;
  uint64_t generation_ = 0;
  bool handed_ = false;
};

static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "a published length is read across processes, so it must be lock-free");

// The file system's side: one file's page, made when the file is mapped and released when its last
// File channel closes, since the file system's record of a file can outlive every description of
// it by far.
class PublishedState {
public:
  // Makes the page, publishing what `shown` shows of `size`, `modified` and `allocated`, unless it
  // is made already. False if it could not be, which leaves descriptions asking with File.info.
  bool make(ShownLength &shown, uint64_t size, uint64_t modified, uint64_t allocated) {
    if (state_) {
      return true;
    }

    try {
      auto pages = base::Pageset::create(kPage);
      pages.alloc(0, kPage);
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPage);
      auto at = mapping.map(pages, kPage, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                            mapping.start());
      pages_ = std::move(pages);
      mapping_ = std::move(mapping);
      state_ = new (reinterpret_cast<void *>(at)) FileState();
    } catch (...) {
      return false;
    }

    state_->publish(shown.of(size), modified, shown.held(), allocated);
    return true;
  }

  // A handle a description maps: read-only, so only the file system writes the page.
  base::Pageset share() const {
    return pages_.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                            PagesetRights::kRead);
  }

  bool made() const { return state_ != nullptr; }

  // Drops the file system's hold on the page; a description still mapping it keeps what it last
  // read. The next make() starts a new one.
  void release() {
    state_ = nullptr;
    mapping_ = base::Vmar();
    pages_ = base::Pageset();
  }

  // Called wherever the length, the modification time, the allocated size or the ranges held
  // change, with what `shown` shows of the file's length `size`. Nothing until the page is made.
  void publish(ShownLength &shown, uint64_t size, uint64_t modified, uint64_t allocated) {
    if (state_) {
      state_->publish(shown.of(size), modified, shown.held(), allocated);
    }
  }

  static constexpr size_t kPage = 4096;

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  FileState *state_ = nullptr;
};
} // namespace desktop::filesystem
