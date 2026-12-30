/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading a volume in memory on the build machine
 *   Desktop File System Library
 **********************************************************/
#include "memorydevice.h"

#include <algorithm>
#include <base/pageset.h>
#include <filesystem/format.h>
#include <memory>
#include <string.h>

// The Reader of format.h over a MemoryDevice, for format code built for the build machine, in place
// of reader.cpp's over a block driver. The pools and their buffer sizes are reader.cpp's, so a
// format splits its transfers as it does on the system, but a pool grows rather than making a
// request wait for a buffer: nothing here suspends, so nothing would give one back. Every transfer
// is done by the time it returns.
namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;
constexpr unsigned kReadPool = 0;
constexpr unsigned kClaimPool = 1;
constexpr unsigned kBackgroundPool = 2;
constexpr unsigned kPools = 3;
constexpr size_t kPoolBufferSize[kPools] = {16 * kPageSize, 64 * kPageSize, 256 * kPageSize};

std::vector<MemoryDevice *> &Devices() {
  static std::vector<MemoryDevice *> devices;
  return devices;
}
} // namespace

MemoryDevice::MemoryDevice(uint32_t blockSize, std::vector<uint8_t> contents)
    : blockSize_(blockSize), contents_(std::move(contents)) {
  auto &devices = Devices();
  devices.push_back(this);
  id_ = devices.size();
}

MemoryDevice::~MemoryDevice() { Devices()[id_ - 1] = nullptr; }

MemoryDevice *MemoryDevice::named(ChannelHandle handle) {
  auto id = static_cast<uint64_t>(handle);
  auto &devices = Devices();
  return (id && (id <= devices.size())) ? devices[id - 1] : nullptr;
}

bool MemoryDevice::within(uint64_t block, uint64_t count) const {
  return (block <= blockCount()) && (count <= blockCount() - block);
}

bool MemoryDevice::read(uint64_t block, uint64_t count, uint8_t *into) const {
  if (!within(block, count)) {
    return false;
  }
  memcpy(into, contents_.data() + block * blockSize_, count * blockSize_);
  return true;
}

bool MemoryDevice::write(uint64_t block, uint64_t count, const uint8_t *from) {
  if (!within(block, count)) {
    return false;
  }
  memcpy(contents_.data() + block * blockSize_, from, count * blockSize_);
  if (recording_) {
    events_.push_back(Event{Kind::kWrite, block, count, {from, from + count * blockSize_}});
  }
  return true;
}

bool MemoryDevice::flush() {
  if (recording_) {
    events_.push_back(Event{Kind::kFlush, 0, 0, {}});
  }
  return true;
}

bool MemoryDevice::discard(uint64_t block, uint64_t count) {
  if (!within(block, count)) {
    return false;
  }
  if (recording_) {
    events_.push_back(Event{Kind::kDiscard, block, count, {}});
  }
  return true;
}

struct Reader::State {
  explicit State(base::Executor &executor, MemoryDevice *device = nullptr)
      : executor(executor), device(device) {}

  struct Buffer {
    std::vector<uint8_t> bytes;
    bool held = false;
  };

  // A free buffer of the pool's, or a new one.
  size_t take(unsigned pool) {
    auto &buffers = pools[pool];
    for (size_t index = 0; index < buffers.size(); ++index) {
      if (!buffers[index]->held) {
        buffers[index]->held = true;
        return index;
      }
    }
    buffers.push_back(std::make_unique<Buffer>());
    buffers.back()->bytes.resize(kPoolBufferSize[pool]);
    buffers.back()->held = true;
    return buffers.size() - 1;
  }

  void release(unsigned pool, size_t index) { pools[pool][index]->held = false; }

  // Whether `count` blocks fit `size` bytes from `offset`.
  bool fits(uint64_t count, uint64_t offset, uint64_t size, uint32_t blockSize) const {
    return (offset <= size) && (count <= (size - offset) / blockSize);
  }

  base::Executor &executor;
  MemoryDevice *device;
  bool active = true;
  std::vector<std::unique_ptr<Buffer>> pools[kPools];

  // What pages() answers: a buffer here is no pageset.
  base::PagesetRef pages;
};

Held &Held::operator=(Held &&other) noexcept {
  std::swap(reader_, other.reader_);
  std::swap(pool_, other.pool_);
  std::swap(index_, other.index_);
  return *this;
}

Held::~Held() {
  if (reader_) {
    reader_->state_->release(pool_, index_);
  }
}

uint8_t *Held::data() const { return reader_->state_->pools[pool_][index_]->bytes.data(); }

const base::PagesetRef &Held::pages() const { return reader_->state_->pages; }

size_t Held::size() const { return reader_->state_->pools[pool_][index_]->bytes.size(); }

uint32_t Held::id() const { return static_cast<uint32_t>(index_); }

Reader::Reader(base::Executor &executor, ChannelHandle volume)
    : state_(std::make_unique<State>(executor, MemoryDevice::named(volume))) {}

Reader::Reader(base::Executor &executor) : state_(std::make_unique<State>(executor)) {}

Reader::~Reader() = default;

size_t Reader::bufferSize() const { return kPoolBufferSize[kReadPool]; }

size_t Reader::claimSize() const { return kPoolBufferSize[kClaimPool]; }

base::Executor &Reader::executor() const { return state_->executor; }

base::Async<bool> Reader::describe() {
  auto *device = state_->device;
  blockSize_ = device ? device->blockSize() : kPageSize;
  blockCount_ = device ? device->blockCount() : 0;
  readOnly_ = !device;
  discards_ = device != nullptr;
  pieceBlocks_ = static_cast<uint32_t>(kPoolBufferSize[kClaimPool] / blockSize_);
  co_return true;
}

base::Async<Held> Reader::read(uint64_t block, uint32_t count) {
  auto index = state_->take(kReadPool);
  Held held(*this, kReadPool, index);
  if (!state_->active || !state_->device || !state_->fits(count, 0, held.size(), blockSize_) ||
      !state_->device->read(block, count, held.data())) {
    co_return Held();
  }
  co_return held;
}

base::Async<Held> Reader::claim() { co_return Held(*this, kClaimPool, state_->take(kClaimPool)); }

Held Reader::spare() { return Held(); }

base::Async<Held> Reader::claimBackground() {
  co_return Held(*this, kBackgroundPool, state_->take(kBackgroundPool));
}

base::Async<Held> Reader::buffer() { co_return Held(*this, kReadPool, state_->take(kReadPool)); }

base::Async<bool> Reader::readInto(uint64_t block, uint32_t count, const Held &into,
                                   uint64_t offset) {
  co_return state_->active && state_->device &&
      state_->fits(count, offset, into.size(), blockSize_) &&
      state_->device->read(block, count, into.data() + offset);
}

base::Async<bool> Reader::readSegments(const std::vector<Segment> &segments, const Held &into) {
  if (!state_->active || !state_->device || (segments.size() > kReadSegments)) {
    co_return false;
  }
  for (const auto &segment : segments) {
    if (!state_->fits(segment.count, segment.offset, into.size(), blockSize_) ||
        !state_->device->read(segment.block, segment.count, into.data() + segment.offset)) {
      co_return false;
    }
  }
  co_return true;
}

base::Async<bool> Reader::writeFrom(uint64_t block, uint32_t count, const Held &from,
                                    uint64_t offset) {
  co_return state_->active && state_->device &&
      state_->fits(count, offset, from.size(), blockSize_) &&
      state_->device->write(block, count, from.data() + offset);
}

base::Async<bool> Reader::write(uint64_t block, uint32_t count, const Held &held) {
  co_return state_->active && state_->device && state_->fits(count, 0, held.size(), blockSize_) &&
      state_->device->write(block, count, held.data());
}

base::Async<bool> Reader::flush() {
  co_return state_->active && (!state_->device || state_->device->flush());
}

base::Async<bool> Reader::discard(const std::vector<Range> &ranges) {
  if (!state_->active || !discards_) {
    co_return false;
  }
  for (const auto &range : ranges) {
    if (!state_->device->discard(range.block, range.count)) {
      co_return false;
    }
  }
  co_return true;
}

base::Async<bool> Reader::quiet() { co_return state_->active; }

base::Async<bool> Reader::zero(uint64_t block, uint32_t count) {
  if (!state_->active || !state_->device) {
    co_return false;
  }
  std::vector<uint8_t> zeroes(size_t{count} * blockSize_);
  co_return state_->device->write(block, count, zeroes.data());
}

void Reader::cancel() { state_->active = false; }
} // namespace desktop::filesystem
