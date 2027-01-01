/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU's memory
 *   Desktop Drivers
 **********************************************************/
#include "memory.h"

#include "mmu.h"

#include <algorithm>
#include <base/error.h>
#include <cstring>
#include <exception>
#include <iterator>

namespace desktop::apple_gpu {
namespace {
// The processor's page, one of which each address the kernel reports is for.
constexpr size_t kSmallPage = 0x1000;

// How many tables are made at once.
constexpr size_t kTablesAtOnce = 64;
} // namespace

Buffer::Buffer(base::DeviceRef device, size_t size, Use use, const base::Process *payer)
    : device_(device), size_(wholePages(size)), use_(use) {
  std::vector<uint64_t> addresses(size_ / kSmallPage);
  pageset_ =
      device_.allocate(size_, 0, addresses.data(), (use == Use::kClient) ? kPagesetRevocable : 0);
  try {
    if (payer) {
      pageset_.charge(payer->handle());
    }
    pages_.reserve(size_ / kPage);
    for (size_t i = 0; i < addresses.size(); i += kPage / kSmallPage) {
      pages_.push_back(addresses[i]);
    }
    if (use == Use::kDriver) {
      mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size_);
      bytes_ =
          reinterpret_cast<uint8_t *>(mapping_.map(pageset_, size_, MemoryPermissions::kReadWrite,
                                                   MemoryCache::kWriteBack, 0, mapping_.start()));
    }
  } catch (...) {
    (void)base::deviceUnmap(device_.handle(), pageset_.handle());
    throw;
  }
}

Buffer::~Buffer() {
  if (use_ == Use::kClient) {
    pageset_.revoke();
  }
  (void)base::deviceUnmap(device_.handle(), pageset_.handle());
}

std::optional<TableMemory> Tables::take() {
  if (free_.empty()) {
    try {
      auto block = std::make_unique<Buffer>(device_, kTablesAtOnce * kPage);
      for (size_t i = kTablesAtOnce; i-- > 0;) {
        free_.push_back(
            {block->place(i * kPage), reinterpret_cast<uint64_t *>(block->bytes() + i * kPage)});
      }
      blocks_.push_back(std::move(block));
    } catch (const std::exception &) {
      return std::nullopt;
    }
  }
  auto table = free_.back();
  free_.pop_back();
  std::memset(table.entries, 0, kPage);
  return table;
}

void Tables::give(const TableMemory &table) { free_.push_back(table); }

Block &Block::operator=(Block &&other) noexcept {
  if (this != &other) {
    reset();
    heap_ = std::exchange(other.heap_, nullptr);
    address_ = other.address_;
    bytes_ = other.bytes_;
    size_ = other.size_;
  }
  return *this;
}

void Block::reset() {
  if (auto *heap = std::exchange(heap_, nullptr)) {
    heap->free(address_, size_);
  }
}

void Ranges::add(uint64_t address, uint64_t size) {
  auto after = free_.lower_bound(address);
  if ((after != free_.end()) && (address + size == after->first)) {
    size += after->second;
    after = free_.erase(after);
  }
  if (after != free_.begin()) {
    auto before = std::prev(after);
    if (before->first + before->second == address) {
      before->second += size;
      return;
    }
  }
  free_.emplace(address, size);
}

std::optional<uint64_t> Ranges::take(uint64_t size, uint64_t alignment) {
  for (auto range = free_.begin(); range != free_.end(); ++range) {
    auto start = (range->first + alignment - 1) & ~(alignment - 1);
    auto end = range->first + range->second;
    if ((start > end) || (end - start < size)) {
      continue;
    }
    if (start > range->first) {
      range->second = start - range->first;
    } else {
      free_.erase(range);
    }
    if (start + size < end) {
      free_.emplace(start + size, end - start - size);
    }
    return start;
  }
  return std::nullopt;
}

Heap::Heap(base::DeviceRef device, AddressSpace &space, uint64_t start, uint64_t end,
           Protection protection, size_t step, size_t alignment,
           std::shared_ptr<const base::Process> payer)
    : device_(device), space_(space), next_(start), end_(end), protection_(protection), step_(step),
      alignment_(alignment), payer_(std::move(payer)),
      cached_(protection == protection::kFirmware || protection == protection::kBoth ||
              protection == protection::kFirmwareGpuRead) {}

Heap::~Heap() {
  for (const auto &chunk : chunks_) {
    space_.unmap(chunk.address, chunk.buffer->size());
  }
}

Block Heap::allocate(size_t size, size_t alignment) {
  size = (std::max<size_t>(size, 1) + kUnit - 1) & ~(kUnit - 1);
  alignment = std::max(alignment, alignment_);
  for (;;) {
    if (auto start = free_.take(size, alignment)) {
      auto *bytes = at(*start);
      std::memset(bytes, 0, size);
      return Block(*this, *start, bytes, size);
    }

    // A chunk is followed by a page of nothing.
    auto more = std::max<uint64_t>(wholePages(size + alignment), step_);
    if (more + kPage > end_ - next_) {
      base::raise(SystemCallError::kNoMemory);
    }
    Chunk chunk{next_, std::make_unique<Buffer>(device_, more, Buffer::Use::kDriver, payer_.get())};
    chunks_.reserve(chunks_.size() + 1);
    if (!space_.map(chunk.address, *chunk.buffer, 0, more, protection_)) {
      base::raise(SystemCallError::kNoMemory);
    }
    next_ += more + kPage;
    chunks_.push_back(std::move(chunk));
    free_.add(chunks_.back().address, more);
  }
}

void Heap::free(uint64_t address, size_t size) {
  if (cached_) {
    aside_.emplace_back(address, size);
    asideSize_ += size;
  } else {
    free_.add(address, size);
  }
}

void Heap::reuse(size_t marked) {
  for (size_t i = 0; i < marked; ++i) {
    free_.add(aside_[i].first, aside_[i].second);
    asideSize_ -= aside_[i].second;
  }
  aside_.erase(aside_.begin(), aside_.begin() + static_cast<ptrdiff_t>(marked));
}

uint8_t *Heap::at(uint64_t address) const {
  auto after =
      std::upper_bound(chunks_.begin(), chunks_.end(), address,
                       [](uint64_t value, const Chunk &chunk) { return value < chunk.address; });
  const auto &chunk = *std::prev(after);
  return chunk.buffer->bytes() + (address - chunk.address);
}
} // namespace desktop::apple_gpu
