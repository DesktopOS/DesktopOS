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

// A file's length and modification time, which its file system publishes in a page of their own
// that every description of the file maps read-only (File.map's `state` in
// services/filesystem.capnp). A description reads them there rather than asking with File.info, so
// a read notices at once that another description shortened the file, and fstat sends no message.
// See services/files.md#libc-descriptors-and-concurrency.
//
// A sequence lock: the file system, the only writer, makes the sequence odd, writes, and makes it
// even again, and a reader that saw it odd or changed reads again. The fields are atomics so a
// reader racing the writer reads a stale value rather than undefined behavior.
struct FileState {
  std::atomic<uint64_t> sequence{0};
  std::atomic<uint64_t> size{0};
  std::atomic<uint64_t> modified{0};

  // The writer's side. One writer: the file system serves each file from one thread.
  void publish(uint64_t newSize, uint64_t newModified) {
    auto at = sequence.load(std::memory_order_relaxed);
    sequence.store(at + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    size.store(newSize, std::memory_order_relaxed);
    modified.store(newModified, std::memory_order_relaxed);
    sequence.store(at + 2, std::memory_order_release);
  }

  // The reader's side: a size and time published together.
  void read(uint64_t &readSize, uint64_t &readModified) const {
    for (;;) {
      auto before = sequence.load(std::memory_order_acquire);
      if (before & 1) {
        continue;
      }
      readSize = size.load(std::memory_order_relaxed);
      readModified = modified.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (sequence.load(std::memory_order_relaxed) == before) {
        return;
      }
    }
  }
};

// How much of a file's length its descriptions are shown while writes that grew it are still
// storing. File.allocate with `store` holds the range a write fills, and File.stored confirms it
// once the bytes are there; the length shown stops where the first range still held starts, so no
// reader reaches a byte before it is stored. See File.allocate in services/filesystem.capnp.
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
  // shown. Whether it was held, which the owner then confirms.
  bool hold(uint64_t start, uint64_t end, const void *owner, uint64_t size) {
    if (end <= of(size)) {
      return false;
    }
    held_.push_back(Held{start, end, owner});
    return true;
  }

  // Confirms a range `owner` held, or with `end` zero every range it holds. Whether more is shown.
  bool confirm(uint64_t start, uint64_t end, const void *owner, uint64_t size) {
    auto before = of(size);
    std::erase_if(held_, [&](const Held &held) {
      return (held.owner == owner) && (!end || ((held.start == start) && (held.end == end)));
    });
    return of(size) > before;
  }

  // Forgets every range held, for a length set outright: the whole of it is shown.
  void clear() { held_.clear(); }

private:
  struct Held {
    uint64_t start;
    uint64_t end;
    const void *owner;
  };

  uint64_t shown_ = 0;
  std::vector<Held> held_;
};

static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "a published length is read across processes, so it must be lock-free");

// The file system's side: one file's page, made when the file is mapped and released when its last
// File channel closes, since the file system's record of a file can outlive every description of
// it by far.
class PublishedState {
public:
  // Makes the page, publishing `size` and `modified`, unless it is made already. False if it could
  // not be, which leaves descriptions asking with File.info.
  bool make(uint64_t size, uint64_t modified) {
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

    state_->publish(size, modified);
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

  // Called wherever the length or the modification time changes. Nothing until the page is made.
  void publish(uint64_t size, uint64_t modified) {
    if (state_) {
      state_->publish(size, modified);
    }
  }

  static constexpr size_t kPage = 4096;

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  FileState *state_ = nullptr;
};
} // namespace desktop::filesystem
