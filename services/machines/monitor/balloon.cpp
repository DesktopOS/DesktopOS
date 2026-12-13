/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's balloon
 *   Desktop Machines Service
 **********************************************************/
#include "balloon.h"
#include <base/log.h>
#include <stddef.h>
#include <string.h>
#include <utility>

namespace desktop::machines::monitor::virtio {
namespace {

// Features (virtio 1.2, 5.5.3): statistics, giving pages back as Linux runs out of memory, and
// reporting free memory. Linux tells the host of nothing before it uses a page it gave up, which
// the host need not hear of: the page reads as zeroes.
constexpr uint64_t kStatisticsFeature = uint64_t{1} << 1;
constexpr uint64_t kDeflateOnOutOfMemory = uint64_t{1} << 2;
constexpr uint64_t kReportingFeature = uint64_t{1} << 5;

constexpr unsigned kInflate = 0;
constexpr unsigned kDeflate = 1;
constexpr unsigned kNoQueue = ~0u;

constexpr uint64_t kPage = 4096;

// The statistics Linux sends: a tag and a value, packed, each.
constexpr size_t kStatisticSize = 10;
constexpr uint16_t kMemoryFree = 4;
constexpr uint16_t kMemoryTotal = 5;
constexpr uint16_t kMemoryAvailable = 6;
constexpr uint16_t kCaches = 7;

struct Configuration {
  uint32_t pages;
  uint32_t actual;
  uint32_t command;
  uint32_t poison;
};
} // namespace

Balloon::Balloon(Memory &memory, std::function<void()> raise)
    : Device(kBalloon, kStatisticsFeature | kDeflateOnOutOfMemory | kReportingFeature, 4, memory,
             std::move(raise)),
      statisticsQueue_(kNoQueue), reportingQueue_(kNoQueue) {
  // Linux reports as many blocks at once as the reporting queue takes buffers, and only while
  // that many more are free than it keeps in reserve: 32 blocks of 2 MiB, as QEMU has. The queue
  // is the third or the fourth, as the driver accepts statistics or not, and the statistics queue
  // holds one buffer.
  queue(2).limit(32);
  queue(3).limit(32);
}

void Balloon::started() {
  auto next = kDeflate + 1;
  statisticsQueue_ = (negotiated() & kStatisticsFeature) ? next++ : kNoQueue;
  reportingQueue_ = (negotiated() & kReportingFeature) ? next++ : kNoQueue;

  // Linux gives the statistics queue its first buffer, and notifies, before it sets DRIVER_OK,
  // when the transport does not pass notifications on. Without it Linux never sends another.
  if ((statisticsQueue_ != kNoQueue) && queue(statisticsQueue_).usable()) {
    notified(statisticsQueue_);
  }
}

bool Balloon::save(Saved &saved) {
  Device::save(saved);
  saved.put(statisticsQueue_).put(reportingQueue_).put(holding_).put(holdingHead_);
  saved.put(statistics_).put(target_).put(held_).put(reported_);
  return true;
}

bool Balloon::load(Loaded &loaded) {
  return Device::load(loaded) && loaded.get(statisticsQueue_) && loaded.get(reportingQueue_) &&
         loaded.get(holding_) && loaded.get(holdingHead_) && loaded.get(statistics_) &&
         loaded.get(target_) && loaded.get(held_) && loaded.get(reported_);
}

void Balloon::reset() {
  statisticsQueue_ = reportingQueue_ = kNoQueue;
  holding_ = false;
  statistics_ = {};
  held_ = 0;
}

uint32_t Balloon::configuration(uint64_t offset, unsigned size) {
  Configuration configuration = {target_, held_, 0, 0};
  return field(&configuration, sizeof(configuration), offset, size);
}

void Balloon::configure(uint64_t offset, unsigned size, uint32_t value) {
  if ((offset == offsetof(Configuration, actual)) && (size == 4)) {
    held_ = value;
  }
}

void Balloon::target(uint32_t pages) {
  if (pages == target_) {
    return;
  }
  target_ = pages;
  if (running()) {
    changed();
  }
}

void Balloon::refresh() {
  if (!holding_ || !running() || (statisticsQueue_ == kNoQueue)) {
    return;
  }
  auto &requests = queue(statisticsQueue_);
  if (!requests.usable()) {
    return;
  }
  holding_ = false;
  requests.give(memory_, holdingHead_, 0);
  if (requests.interrupts(memory_)) {
    used();
  }
}

void Balloon::notified(unsigned index) {
  auto &requests = queue(index);
  Chain chain;
  if (index == statisticsQueue_) {
    // Linux makes its statistics available and waits until asked for more.
    while (requests.take(memory_, chain)) {
      if (holding_) {
        requests.give(memory_, holdingHead_, 0);
      }
      statistics(chain);
      holding_ = true;
      holdingHead_ = chain.head;
    }
    return;
  }

  bool any = false;
  while (requests.take(memory_, chain)) {
    if (index == kInflate) {
      inflate(chain);
    } else if (index == reportingQueue_) {
      report(chain);
    }
    // Pages given back need nothing: the guest reads zeroes from them.
    requests.give(memory_, chain.head, 0);
    any = true;
  }
  if (any && requests.interrupts(memory_)) {
    used();
  }
}

void Balloon::inflate(const Chain &chain) {
  // Runs of pages that are together in this process are discarded at once.
  const uint8_t *start = nullptr;
  uint64_t run = 0;
  auto flush = [&] {
    if (run) {
      (void)memory_.discard(start, run);
    }
    start = nullptr;
    run = 0;
  };
  auto size = chain.readableSize();
  for (size_t offset = 0; offset + sizeof(uint32_t) <= size; offset += sizeof(uint32_t)) {
    uint32_t number = 0;
    chain.read(offset, &number, sizeof(number));
    auto *page = memory_.at(uint64_t{number} * kPage, kPage);
    if (!page) {
      continue;
    }
    if (start && (page == start + run)) {
      run += kPage;
      continue;
    }
    flush();
    start = page;
    run = kPage;
  }
  flush();
}

void Balloon::report(const Chain &chain) {
  // Free blocks of 2 MiB or more, each a buffer Linux leaves alone until it is given back.
  uint64_t bytes = 0;
  for (auto &buffer : chain.writable) {
    if (memory_.discard(buffer.data, buffer.size) == SystemCallError::kSuccess) {
      bytes += buffer.size;
    }
  }
  reported_ += bytes;
  base::logDebug("Linux reported %llu KiB free.", static_cast<unsigned long long>(bytes >> 10));
}

void Balloon::statistics(const Chain &chain) {
  Statistics statistics;
  statistics.known = true;
  auto size = chain.readableSize();
  for (size_t offset = 0; offset + kStatisticSize <= size; offset += kStatisticSize) {
    uint8_t entry[kStatisticSize];
    chain.read(offset, entry, sizeof(entry));
    uint16_t tag;
    uint64_t value;
    memcpy(&tag, entry, sizeof(tag));
    memcpy(&value, entry + sizeof(tag), sizeof(value));
    switch (tag) {
    case kMemoryFree:
      statistics.free = value;
      break;
    case kMemoryTotal:
      statistics.total = value;
      break;
    case kMemoryAvailable:
      statistics.available = value;
      break;
    case kCaches:
      statistics.caches = value;
      break;
    default:
      break;
    }
  }
  statistics_ = statistics;
}
} // namespace desktop::machines::monitor::virtio
