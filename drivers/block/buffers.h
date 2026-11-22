/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Buffers a block driver lends its callers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// The transfer buffers behind Block.allocate and AtaPort.allocate: memory the driver creates and
// maps once, and lends to one connection by handle and id. See drivers/block.capnp for why the
// driver creates them rather than taking the caller's.
namespace desktop::block {

// What one Block connection may hold at once. A buffer as large as sysinstall copies in, and
// enough for a mounted volume's Reader with room to spare: four 64 KB and four 256 KB buffers, and
// four 256 KB more for background reads, which it borrows through a window of its own if the
// driver opens one (library/filesystem/reader.cpp).
constexpr uint64_t kLargestBuffer = 1 << 20;
constexpr size_t kMostBuffers = 16;
constexpr uint64_t kMostBytes = 4 << 20;

// The rights the caller's handle carries: everything but kRevoke, which would let it take the
// pages out from under the driver's mapping, and kExecute. kAlloc stays because pagerCollectPages
// requires it of the buffer it collects into; the worst it allows is pages that read as zeroes.
constexpr PagesetRights kLentRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                      PagesetRights::kObserve | PagesetRights::kRead |
                                      PagesetRights::kWrite | PagesetRights::kAlloc;

// One buffer, mapped here for as long as anything holds it. A transfer holds it as well as the
// table, so releasing one mid-transfer leaves the mapping until the transfer is done.
class Buffer {
public:
  // Whole pages, allocated now, so a transfer copies into memory that is already there.
  explicit Buffer(size_t size);

  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;

  uint8_t *base() const { return base_; }
  size_t size() const { return size_; }

  // A handle for the caller, with kLentRights.
  base::Pageset lend() const;

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *base_ = nullptr;
  size_t size_;
};

// One connection's buffers, by id. Ids are this connection's only, so one caller cannot name
// another's buffer.
class Buffers {
public:
  explicit Buffers(size_t mostBuffers = kMostBuffers, uint64_t mostBytes = kMostBytes,
                   uint64_t largest = kLargestBuffer)
      : mostBuffers_(mostBuffers), mostBytes_(mostBytes), largest_(largest) {}

  // Creates and maps a buffer of `size` bytes rounded up to whole pages, and returns its id and the
  // caller's handle. kInvalid for zero bytes, kOutOfBounds past a limit, and kNoMemory when the
  // pages cannot be had.
  SystemCallError allocate(uint64_t size, uint32_t &id, base::Pageset &lent);

  // False if no buffer has this id.
  bool release(uint32_t id);

  // The buffer a transfer names, which it holds until done. kNotFound if no buffer has this id,
  // and kOutOfBounds if [offset, offset + length) does not lie within it.
  SystemCallError find(uint32_t id, uint64_t offset, uint64_t length,
                       std::shared_ptr<Buffer> &into) const;

  // Whether this connection holds a buffer with this id.
  bool holds(uint32_t id) const;

  // Releases every buffer, as when the connection ends.
  void clear();

private:
  struct Entry {
    uint32_t id;
    std::shared_ptr<Buffer> buffer;
  };

  size_t mostBuffers_;
  uint64_t mostBytes_;
  uint64_t largest_;
  std::vector<Entry> entries_;
  uint64_t bytes_ = 0;
  uint32_t next_ = 1;
};

// Answers an allocate call (Block's or AtaPort's, which have the same shape) from `buffers`.
template <typename Context> void answerAllocate(Buffers &buffers, Context &context) {
  uint32_t id = 0;
  base::Pageset lent;
  auto status = buffers.allocate(context.params().getSize(), id, lent);
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    return;
  }

  context.results().setBuffer(id);
  context.handles.pages = std::move(lent);
  context.reply();
}

// Answers a release call from `buffers`.
template <typename Context> void answerRelease(Buffers &buffers, Context &context) {
  if (!buffers.release(context.params().getBuffer())) {
    context.fail(SystemCallError::kNotFound);
    return;
  }

  context.reply();
}
} // namespace desktop::block
