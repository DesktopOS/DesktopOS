/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory files in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "memoryfiles.h"

#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/seek-whence.h>
#include <algorithm>
#include <base/handle.h>
#include <base/system/object.h>
#include <new>
#include <string.h>

namespace desktop::files {
namespace {

constexpr uint64_t kPageSize = 0x1000;

// The longest a memory file can grow, the bound files.cpp gives a write to any file.
constexpr uint64_t kLongest = uint64_t{1} << 44;

// What a pageset holding a memory file's state allows the processes it is passed to: mapping it to
// read and write, and passing it on.
constexpr auto kStateRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                              PagesetRights::kObserve | PagesetRights::kRead |
                              PagesetRights::kWrite;

// What pagesetCreate gives its caller without kPagesetRevocable.
constexpr auto kCreatedRights =
    PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kObserve |
    PagesetRights::kRead | PagesetRights::kWrite | PagesetRights::kExecute | PagesetRights::kAlloc;

constexpr int kSeals =
    F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_FUTURE_WRITE;

const uint8_t kZeroes[kPageSize] = {};

uint64_t roundUp(uint64_t value) { return (value + kPageSize - 1) & ~(kPageSize - 1); }

int errorOf(SystemCallError error) {
  switch (error) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kNoMemory:
    return ENOMEM;
  case SystemCallError::kAccessDenied:
    return EBADF;
  case SystemCallError::kFault:
    return EFAULT;
  default:
    return EIO;
  }
}

// A pageset another process sent, which the kernel describes as one that cannot be revoked: a
// revoked one would fault on the next read.
bool lasting(Handle pages, ObjectInfo &about) {
  return (base::objectInfo(pages, &about) == SystemCallError::kSuccess) &&
         (about.type == ObjectType::kPageset) && !(about.pageset.flags & kPagesetRevocable);
}
} // namespace

MemoryFile::MemoryFile(PagesetHandle pages, HandleRights rights, uint64_t claimed)
    : pages_(pages), rights_(rights), claimed_(claimed) {}

int MemoryFile::create(bool sealable, base::Pageset &pages, std::unique_ptr<MemoryFile> &made) {
  // A pageset cannot be empty, so the file starts with a page it does not use yet.
  try {
    auto created = base::PagesetRef::create(kPageSize);
    created.alloc(0, kPageSize);
    made.reset(new MemoryFile(created.handle(), HandleRights(kCreatedRights), kPageSize));
    pages = std::move(created);
  } catch (...) {
    return ENOMEM;
  }

  made->ownState_.seals.store(sealable ? 0 : F_SEAL_SEAL);
  return 0;
}

int MemoryFile::open(PagesetHandle pages, HandleRights rights, base::Pageset state,
                     std::unique_ptr<MemoryFile> &opened) {
  ObjectInfo held{};
  ObjectInfo about{};
  if (!lasting(pages, held) || !lasting(state.handle(), about) ||
      (about.pageset.size < kPageSize)) {
    return EINVAL;
  }

  try {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
    auto *shared = reinterpret_cast<MemoryFileState *>(
        mapping.map(state, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                    mapping.start()));

    // Every page below the length is claimed, unless the sender published one its pageset does not
    // reach.
    auto length = std::min<uint64_t>(shared->length.load(), held.pageset.size);
    opened.reset(new MemoryFile(pages, rights, roundUp(length)));
    opened->state_ = shared;
    opened->statePages_ = std::move(state);
    opened->stateMapping_ = std::move(mapping);
  } catch (...) {
    return ENOMEM;
  }
  return 0;
}

int MemoryFile::read(void *into, size_t count, long *transferred) {
  std::lock_guard held(lock_);

  // The bytes are taken from the position before they are copied, so a process sharing the
  // description reading at once goes on from after them.
  auto &position = state_->position;
  auto at = position.load();
  size_t moved = 0;
  do {
    if (auto error = readable(at, count, moved)) {
      return error;
    }
  } while (!position.compare_exchange_weak(at, at + moved));

  if (moved) {
    memcpy(into, at_ + at, moved);
  }
  *transferred = static_cast<long>(moved);
  return 0;
}

int MemoryFile::readAt(void *into, size_t count, uint64_t offset, long *transferred) {
  std::lock_guard held(lock_);
  size_t moved = 0;
  if (auto error = readable(offset, count, moved)) {
    return error;
  }
  if (moved) {
    memcpy(into, at_ + offset, moved);
  }
  *transferred = static_cast<long>(moved);
  return 0;
}

int MemoryFile::write(const void *from, size_t count, long *transferred) {
  std::lock_guard held(lock_);
  if (auto error = writable()) {
    return error;
  }
  if (!count) {
    *transferred = 0;
    return 0;
  }

  // As for reading, the bytes are taken from the position first, and what is not copied is given
  // back unless the position has moved on since.
  auto &position = state_->position;
  auto at = position.fetch_add(count);
  size_t copied = 0;
  auto error = store(from, count, at, copied);
  if (copied < count) {
    auto taken = at + count;
    (void)position.compare_exchange_strong(taken, at + copied);
  }
  if (error && !copied) {
    return error;
  }
  *transferred = static_cast<long>(copied);
  return 0;
}

int MemoryFile::writeAt(const void *from, size_t count, uint64_t offset, long *transferred) {
  std::lock_guard held(lock_);
  if (auto error = writable()) {
    return error;
  }

  size_t copied = 0;
  auto error = count ? store(from, count, offset, copied) : 0;
  if (error && !copied) {
    return error;
  }
  *transferred = static_cast<long>(copied);
  return 0;
}

int MemoryFile::seek(int64_t offset, int whence, int64_t *position) {
  std::lock_guard held(lock_);
  auto &at = state_->position;

  // SEEK_CUR moves on from the position as it is when it moves, which a process sharing the
  // description may have moved meanwhile.
  if (whence == SEEK_CUR) {
    auto current = at.load();
    int64_t reached = 0;
    do {
      if (__builtin_add_overflow(static_cast<int64_t>(current), offset, &reached) ||
          (reached < 0)) {
        return EINVAL;
      }
    } while (!at.compare_exchange_weak(current, static_cast<uint64_t>(reached)));
    *position = reached;
    return 0;
  }

  int64_t from = 0;
  if (whence == SEEK_END) {
    from = static_cast<int64_t>(state_->length.load());
  } else if (whence != SEEK_SET) {
    return EINVAL;
  }

  int64_t reached = 0;
  if (__builtin_add_overflow(from, offset, &reached) || (reached < 0)) {
    return EINVAL;
  }
  at.store(static_cast<uint64_t>(reached));
  *position = reached;
  return 0;
}

int MemoryFile::resize(uint64_t length) {
  std::lock_guard held(lock_);
  if (!hasRights(rights_, HandleRights(PagesetRights::kWrite))) {
    return EBADF;
  }
  if (length > kLongest) {
    return EFBIG;
  }

  auto had = state_->length.load();
  auto seals = state_->seals.load();
  if (((length < had) && (seals & F_SEAL_SHRINK)) || ((length > had) && (seals & F_SEAL_GROW))) {
    return EPERM;
  }

  if (length > had) {
    if (auto error = claim(length)) {
      return error;
    }
  } else if (length < had) {
    // The rest of the new last page, then every page past it, not just to the old length: a
    // mapping made while the file was longer can store past its end, and those pages must read as
    // zeroes if it grows over them again. A store racing this can still be lost or kept.
    auto page = roundUp(length);
    if (length < page) {
      size_t zeroed = page - length;
      if (auto error = errorOf(base::pagesetWrite(pages_, length, kZeroes, &zeroed))) {
        return error;
      }
    }

    ObjectInfo about{};
    if (base::objectInfo(pages_, &about) != SystemCallError::kSuccess) {
      return EIO;
    }
    if (about.pageset.size > page) {
      if (auto error = errorOf(base::pagesetDiscard(pages_, page, about.pageset.size - page))) {
        return error;
      }
    }
  }

  state_->length.store(length);
  return 0;
}

int MemoryFile::allocate(uint64_t end) {
  std::lock_guard held(lock_);
  if (!hasRights(rights_, HandleRights(PagesetRights::kWrite))) {
    return EBADF;
  }
  if (end > kLongest) {
    return EFBIG;
  }

  auto length = state_->length.load();
  if (end <= length) {
    return 0;
  }
  if (state_->seals.load() & F_SEAL_GROW) {
    return EPERM;
  }
  if (auto error = claim(end)) {
    return error;
  }
  while ((length < end) && !state_->length.compare_exchange_weak(length, end)) {
  }
  return 0;
}

uint64_t MemoryFile::length() {
  std::lock_guard held(lock_);
  return state_->length.load();
}

int MemoryFile::seal(int adding, int *seals) {
  std::lock_guard held(lock_);
  auto &sealed = state_->seals;
  auto current = sealed.load();
  if (adding) {
    if (adding & ~kSeals) {
      return EINVAL;
    }
    if (!hasRights(rights_, HandleRights(PagesetRights::kWrite))) {
      return EPERM;
    }
    do {
      if (current & F_SEAL_SEAL) {
        return EPERM;
      }
    } while (!sealed.compare_exchange_weak(current, current | static_cast<uint32_t>(adding)));
    current |= static_cast<uint32_t>(adding);
  }
  *seals = static_cast<int>(current);
  return 0;
}

bool MemoryFile::writeSealed() {
  std::lock_guard held(lock_);
  return (state_->seals.load() & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) != 0;
}

int MemoryFile::share(Handle *state) {
  std::lock_guard held(lock_);
  if (!statePages_.valid()) {
    try {
      auto pages = base::PagesetRef::create(kPageSize);
      pages.alloc(0, kPageSize);
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      auto *at =
          reinterpret_cast<void *>(mapping.map(pages, kPageSize, MemoryPermissions::kReadWrite,
                                               MemoryCache::kWriteBack, 0, mapping.start()));
      auto *shared = new (at) MemoryFileState;
      shared->length.store(ownState_.length.load());
      shared->position.store(ownState_.position.load());
      shared->seals.store(ownState_.seals.load());
      state_ = shared;
      statePages_ = std::move(pages);
      stateMapping_ = std::move(mapping);
    } catch (...) {
      return ENOMEM;
    }
  }

  PagesetHandle duplicate;
  if (base::handleDuplicate(statePages_.handle(), kStateRights, &duplicate) !=
      SystemCallError::kSuccess) {
    return ENOMEM;
  }
  *state = duplicate;
  return 0;
}

int MemoryFile::writable() const {
  if (!hasRights(rights_, HandleRights(PagesetRights::kWrite))) {
    return EBADF;
  }
  return (state_->seals.load() & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) ? EPERM : 0;
}

int MemoryFile::store(const void *from, size_t count, uint64_t at, size_t &copied) {
  copied = 0;
  auto end = at + count;
  if ((end < at) || (end > kLongest)) {
    return EFBIG;
  }

  if (end > state_->length.load()) {
    if (state_->seals.load() & F_SEAL_GROW) {
      return EPERM;
    }
    if (auto error = claim(end)) {
      return error;
    }
  }

  // Through the kernel rather than a mapping of this process's, which a file another holder grew
  // would have to be mapped again for.
  size_t done = count;
  auto status = base::pagesetWrite(pages_, at, from, &done);
  copied = done;

  // The length is published once the bytes are there, so a reader never finds zeroes where a
  // write went.
  auto reached = at + done;
  auto length = state_->length.load();
  while (done && (length < reached) && !state_->length.compare_exchange_weak(length, reached)) {
  }
  return errorOf(status);
}

int MemoryFile::claim(uint64_t end) {
  auto wants = roundUp(end);
  if (wants <= claimed_) {
    return 0;
  }

  ObjectInfo about{};
  if (base::objectInfo(pages_, &about) != SystemCallError::kSuccess) {
    return EIO;
  }
  if (about.pageset.size < wants) {
    // Another holder growing it at once can make this a shrink, which is refused.
    auto status = base::pagesetResize(pages_, wants);
    if ((status != SystemCallError::kSuccess) &&
        ((base::objectInfo(pages_, &about) != SystemCallError::kSuccess) ||
         (about.pageset.size < wants))) {
      return errorOf(status);
    }
  }

  // From what this process last claimed rather than from the old length: a holder that has grown
  // the pageset may not have claimed its pages yet, and claiming a page twice changes nothing.
  if (auto error = errorOf(base::pagesetAlloc(pages_, claimed_, wants - claimed_))) {
    return error;
  }
  claimed_ = wants;
  return 0;
}

int MemoryFile::readable(uint64_t at, size_t count, size_t &available) {
  available = 0;
  auto length = state_->length.load();
  if ((at >= length) || !count) {
    return 0;
  }
  auto end = at + std::min<uint64_t>(count, length - at);

  auto extent = roundUp(end);
  if (extent > reservation_.size()) {
    // A sender's published length can reach past its pageset, which no holder grows it to.
    ObjectInfo about{};
    if (base::objectInfo(pages_, &about) != SystemCallError::kSuccess) {
      return EIO;
    }
    extent = std::min<uint64_t>(extent, about.pageset.size);
    if (extent > reservation_.size()) {
      try {
        auto reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));
        at_ = reinterpret_cast<const uint8_t *>(reservation.map(
            base::PagesetRef(pages_), static_cast<size_t>(extent), MemoryPermissions::kRead,
            MemoryCache::kWriteBack, 0, reservation.start()));
        reservation_ = std::move(reservation);
      } catch (...) {
        // Without read rights the pageset cannot be mapped to read.
        return hasRights(rights_, HandleRights(PagesetRights::kRead)) ? ENOMEM : EBADF;
      }
    }
  }

  end = std::min<uint64_t>(end, reservation_.size());
  available = (end > at) ? static_cast<size_t>(end - at) : 0;
  return 0;
}
} // namespace desktop::files
