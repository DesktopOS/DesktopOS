/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's disk
 *   Desktop VM Manager
 **********************************************************/
#include "disk.h"
#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <errno.h>
#include <filesystem.rpc.h>
#include <string.h>
#include <thread>
#include <unistd.h>

namespace desktop::vms::worker::virtio {
namespace {
// Features.
constexpr uint64_t kSegmentsMost = uint64_t{1} << 2;
constexpr uint64_t kBlockSize = uint64_t{1} << 6;
constexpr uint64_t kFlush = uint64_t{1} << 9;
constexpr uint64_t kDiscard = uint64_t{1} << 13;
constexpr uint64_t kWriteZeroes = uint64_t{1} << 14;

// Requests.
constexpr uint32_t kIn = 0;
constexpr uint32_t kOut = 1;
constexpr uint32_t kFlushRequest = 4;
constexpr uint32_t kIdentify = 8;
constexpr uint32_t kDiscardRequest = 11;
constexpr uint32_t kWriteZeroesRequest = 13;

// Statuses.
constexpr uint8_t kOk = 0;
constexpr uint8_t kFailed = 1;
constexpr uint8_t kUnsupported = 2;

// Offsets are in sectors of 512 bytes, whatever the block size.
constexpr uint64_t kSector = 512;
constexpr uint32_t kBlockBytes = 4096;

// The most bytes one discard or range to zero covers, in sectors, and how many ranges a request
// carries.
constexpr uint32_t kMostClearSectors = (uint32_t{1} << 30) / kSector;
constexpr uint32_t kMostClearRanges = 32;

// What passes through the thread's buffer at once.
constexpr size_t kPiece = size_t{1} << 20;

// What Linux may have written that the host has not been asked to write out.
constexpr uint64_t kMostUnwritten = uint64_t{64} << 20;

// What a request starts with, and each range of a discard or a range to zero.
struct Header {
  uint32_t type;
  uint32_t priority;
  uint64_t sector;
};
struct Range {
  uint64_t sector;
  uint32_t sectors;
  uint32_t flags;
};

// The device's configuration, as far as the features offered reach.
struct [[gnu::packed]] Configuration {
  uint64_t capacity;
  uint32_t sizeMost;
  uint32_t segmentsMost;
  uint16_t cylinders;
  uint8_t heads;
  uint8_t sectors;
  uint32_t blockSize;
  uint8_t physicalExponent;
  uint8_t alignmentOffset;
  uint16_t leastInput;
  uint32_t bestInput;
  uint8_t writeback;
  uint8_t unused;
  uint16_t queues;
  uint32_t mostDiscardSectors;
  uint32_t mostDiscardRanges;
  uint32_t discardAlignment;
  uint32_t mostZeroesSectors;
  uint32_t mostZeroesRanges;
  uint8_t zeroesMayUnmap;
  uint8_t unused2[3];
};
static_assert(sizeof(Configuration) == 60);

// What Linux names the disk by: /sys/block/vda/serial.
constexpr char kSerial[] = "desktop-linux";
} // namespace

Disk::Disk(Memory &memory, std::function<void()> raise, std::mutex &lock, int file, uint64_t size,
           base::Channel holes)
    : Device(kBlock,
             kSegmentsMost | kBlockSize | kFlush |
                 (holes.valid() ? (kDiscard | kWriteZeroes) : uint64_t{0}),
             1, memory, std::move(raise)),
      lock_(lock), file_(file), size_(size & ~uint64_t{kBlockBytes - 1}) {
  if (holes.valid()) {
    holes_ = std::make_unique<base::rpc::Client>(std::move(holes), rpc::File::kInterfaceId);
  }
}

Disk::~Disk() { close(file_); }

void Disk::start() {
  std::thread([this] { serve(); }).detach();
}

uint32_t Disk::configuration(uint64_t offset, unsigned size) {
  Configuration configuration = {};
  configuration.capacity = size_ / kSector;
  configuration.segmentsMost = Queue::kMostSize - 2;
  configuration.blockSize = kBlockBytes;
  configuration.queues = 1;
  if (holes_) {
    configuration.mostDiscardSectors = kMostClearSectors;
    configuration.mostDiscardRanges = kMostClearRanges;
    configuration.discardAlignment = kBlockBytes / kSector;
    configuration.mostZeroesSectors = kMostClearSectors;
    configuration.mostZeroesRanges = kMostClearRanges;
    configuration.zeroesMayUnmap = 1;
  }
  return field(&configuration, sizeof(configuration), offset, size);
}

void Disk::notified(unsigned) {
  pending_ = true;
  wake_.notify_one();
}

void Disk::reset() { ++resets_; }

bool Disk::settle(std::unique_lock<std::mutex> &held) {
  if (!settled_.wait_for(held, kSettleWait, [this] { return waiting_ && !pending_; })) {
    base::logWarning("Linux's disk is still busy.");
    return false;
  }
  return true;
}

bool Disk::save(Saved &saved) {
  Device::save(saved);
  saved.put(size_);
  // What Linux wrote is on the volume before the guest is saved.
  if (fsync(file_) != 0) {
    base::logError("Linux's disk could not be written out (%s).", strerror(errno));
    return false;
  }
  return true;
}

bool Disk::load(Loaded &loaded) {
  uint64_t size = 0;
  return Device::load(loaded) && loaded.get(size) && (size == size_);
}

void Disk::serve() {
  std::unique_lock held(lock_);
  for (;;) {
    waiting_ = true;
    settled_.notify_all();
    wake_.wait(held, [this] { return pending_; });
    waiting_ = false;
    pending_ = false;

    // A chain taken before the driver reset the device is no longer the driver's to be given back.
    auto &requests = queue(0);
    Chain chain;
    while (running() && requests.take(memory_, chain)) {
      auto resets = resets_;
      held.unlock();
      auto written = carry(chain);
      held.lock();
      if (resets != resets_) {
        continue;
      }
      requests.give(memory_, chain.head, written);
      if (requests.interrupts(memory_)) {
        used();
      }
    }
  }
}

uint32_t Disk::carry(Chain &chain) {
  // The status is the last byte the device writes, after any it reads into.
  auto writable = chain.writableSize();
  if (!writable) {
    base::logError("Linux sent its disk a request with nowhere to answer.");
    return 0;
  }
  auto answer = [&](uint8_t status, size_t before) {
    chain.write(writable - 1, &status, 1);
    return static_cast<uint32_t>(before + 1);
  };

  Header header;
  if (chain.read(0, &header, sizeof(header)) != sizeof(header)) {
    return answer(kFailed, 0);
  }
  auto offset = header.sector * kSector;
  switch (header.type) {
  case kIn: {
    auto length = writable - 1;
    auto status = fetch(chain, offset, length);
    return answer(status, (status == kOk) ? length : 0);
  }
  case kOut:
    return answer(store(chain, offset, chain.readableSize() - sizeof(header)), 0);
  case kFlushRequest:
    unwritten_ = 0;
    return answer((fsync(file_) == 0) ? kOk : kFailed, 0);
  case kIdentify: {
    char serial[20] = {};
    memcpy(serial, kSerial, sizeof(kSerial) - 1);
    auto length = std::min(writable - 1, sizeof(serial));
    chain.write(0, serial, length);
    return answer(kOk, length);
  }
  case kDiscardRequest:
  case kWriteZeroesRequest:
    if (!holes_) {
      return answer(kUnsupported, 0);
    }
    return answer(clear(chain, header.type == kWriteZeroesRequest), 0);
  default:
    return answer(kUnsupported, 0);
  }
}

uint8_t Disk::fetch(Chain &chain, uint64_t offset, size_t length) {
  if ((offset > size_) || (length > size_ - offset)) {
    return kFailed;
  }
  for (size_t done = 0; done < length;) {
    auto piece = std::min(length - done, kPiece);
    buffer_.resize(std::max(buffer_.size(), piece));
    auto got = pread(file_, buffer_.data(), piece, static_cast<off_t>(offset + done));
    if (got <= 0) {
      return kFailed;
    }
    chain.write(done, buffer_.data(), static_cast<size_t>(got));
    done += static_cast<size_t>(got);
  }
  return kOk;
}

uint8_t Disk::store(const Chain &chain, uint64_t offset, size_t length) {
  if ((offset > size_) || (length > size_ - offset)) {
    return kFailed;
  }
  for (size_t done = 0; done < length;) {
    auto piece = std::min(length - done, kPiece);
    buffer_.resize(std::max(buffer_.size(), piece));
    chain.read(sizeof(Header) + done, buffer_.data(), piece);
    auto put = pwrite(file_, buffer_.data(), piece, static_cast<off_t>(offset + done));
    if (put <= 0) {
      return kFailed;
    }
    done += static_cast<size_t>(put);
  }

  unwritten_ += length;
  if (unwritten_ >= kMostUnwritten) {
    writeOut();
  }
  return kOk;
}

void Disk::writeOut() {
  unwritten_ = 0;
  if (holes_) {
    rpc::File::Client file(*holes_);
    auto request = file.flushRequest();
    request.setDurable(false);
    // A failure is the next flush's to report, which tries again.
    (void)request.send().wait();
  }
}

uint8_t Disk::clear(const Chain &chain, bool zero) {
  auto count = (chain.readableSize() - sizeof(Header)) / sizeof(Range);
  if (!count || (count > kMostClearRanges)) {
    return kFailed;
  }
  for (size_t index = 0; index < count; ++index) {
    Range range;
    chain.read(sizeof(Header) + index * sizeof(Range), &range, sizeof(range));
    auto offset = range.sector * kSector;
    auto length = uint64_t{range.sectors} * kSector;
    if ((range.sectors > kMostClearSectors) || (offset > size_) || (length > size_ - offset)) {
      return kFailed;
    }
    if (!punch(offset, length, zero)) {
      return kFailed;
    }
  }
  return kOk;
}

bool Disk::punch(uint64_t offset, uint64_t length, bool zero) {
  // The whole pages of the range become a hole. A discard need not do more, and asks nothing of
  // the parts of pages at its ends; zeroes are written there.
  auto first = (offset + kBlockBytes - 1) & ~uint64_t{kBlockBytes - 1};
  auto end = (offset + length) & ~uint64_t{kBlockBytes - 1};
  auto punched = false;
  if (first < end) {
    rpc::File::Client file(*holes_);
    auto request = file.punchHoleRequest();
    request.setOffset(first);
    request.setLength(end - first);
    punched = request.send().wait().ok();
  }
  if (!zero) {
    return true;
  }

  auto clear = [&](uint64_t from, uint64_t to) {
    for (; from < to;) {
      auto piece = static_cast<size_t>(std::min<uint64_t>(to - from, kPiece));
      buffer_.assign(std::max(buffer_.size(), piece), 0);
      auto put = pwrite(file_, buffer_.data(), piece, static_cast<off_t>(from));
      if (put <= 0) {
        return false;
      }
      from += static_cast<uint64_t>(put);
    }
    return true;
  };
  if (!punched) {
    return clear(offset, offset + length);
  }
  return clear(offset, std::min(first, offset + length)) &&
         clear(std::max(end, offset), offset + length);
}
} // namespace desktop::vms::worker::virtio
