/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Buffers a block driver lends its callers
 *   Desktop Drivers
 **********************************************************/
#include "buffers.h"

#include <algorithm>
#include <exception>

namespace desktop::block {
namespace {
constexpr uint64_t kPageSize = 0x1000;
} // namespace

Buffer::Buffer(size_t size)
    : pages_(base::PagesetRef::create(size)),
      mapping_(base::Vmar::reserve(kCurrentAddressSpace, size)), size_(size) {
  pages_.alloc(0, size);
  base_ = reinterpret_cast<uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kReadWrite,
                                                   MemoryCache::kWriteBack, 0, mapping_.start()));
}

base::Pageset Buffer::lend() const { return pages_.duplicate(kLentRights); }

SystemCallError Buffers::allocate(uint64_t size, uint32_t &id, base::Pageset &lent,
                                  uint64_t &rounded) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  // Checked before rounding, which could otherwise wrap a size near the top of the range to zero.
  if (size > largest_) {
    return SystemCallError::kOutOfBounds;
  }

  rounded = (size + kPageSize - 1) & ~(kPageSize - 1);
  if ((entries_.size() >= mostBuffers_) || (rounded > mostBytes_ - bytes_)) {
    return SystemCallError::kOutOfBounds;
  }

  std::shared_ptr<Buffer> buffer;
  try {
    buffer = std::make_shared<Buffer>(static_cast<size_t>(rounded));
    lent = buffer->lend();
  } catch (const std::exception &) {
    return SystemCallError::kNoMemory;
  }

  // The next id not in use and not zero, which a caller can keep as meaning none. With at most
  // mostBuffers_ in use the search ends quickly however long the connection has lived.
  while (!next_ || holds(next_)) {
    ++next_;
  }

  id = next_++;
  entries_.push_back({id, std::move(buffer)});
  bytes_ += rounded;
  return SystemCallError::kSuccess;
}

bool Buffers::release(uint32_t id) {
  auto found = std::find_if(entries_.begin(), entries_.end(),
                            [id](const Entry &entry) { return entry.id == id; });
  if (found == entries_.end()) {
    return false;
  }

  bytes_ -= found->buffer->size();
  entries_.erase(found);
  return true;
}

SystemCallError Buffers::find(uint32_t id, uint64_t offset, uint64_t length,
                              std::shared_ptr<Buffer> &into) const {
  for (const auto &entry : entries_) {
    if (entry.id != id) {
      continue;
    }

    // Subtraction rather than `offset + length <= size`, since that sum could overflow and make a
    // range past the end appear to fit.
    auto size = uint64_t{entry.buffer->size()};
    if ((offset > size) || (length > size - offset)) {
      return SystemCallError::kOutOfBounds;
    }

    into = entry.buffer;
    return SystemCallError::kSuccess;
  }

  return SystemCallError::kNotFound;
}

bool Buffers::holds(uint32_t id) const {
  return std::any_of(entries_.begin(), entries_.end(),
                     [id](const Entry &entry) { return entry.id == id; });
}

void Buffers::clear() {
  entries_.clear();
  bytes_ = 0;
}
} // namespace desktop::block
