/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory the guest plugs in
 *   Desktop VM Manager
 **********************************************************/
#include "hotplug.h"
#include <algorithm>
#include <base/log.h>
#include <stddef.h>
#include <utility>

namespace desktop::vms::worker::virtio {
namespace {

// DesktopOS's own feature, with which the driver writes to the configuration's `exhausted`.
constexpr uint64_t kExhaustedFeature = uint64_t{1} << 23;

// Requests (virtio 1.3, 5.15.6), each a type, padding, and for all but UnplugAll an address and a
// count of blocks.
constexpr uint16_t kPlug = 0;
constexpr uint16_t kUnplug = 1;
constexpr uint16_t kUnplugAll = 2;
constexpr uint16_t kState = 3;

constexpr uint16_t kAck = 0;
constexpr uint16_t kNack = 1;
constexpr uint16_t kError = 3;

constexpr uint16_t kPlugged = 0;
constexpr uint16_t kUnplugged = 1;
constexpr uint16_t kMixed = 2;

struct Request {
  uint16_t type;
  uint16_t padding[3];
  uint64_t address;
  uint16_t blocks;
  uint16_t more[3];
};

struct Response {
  uint16_t type;
  uint16_t padding[3];
  uint16_t state;
};

struct Configuration {
  uint64_t blockSize;
  uint16_t node;
  uint8_t padding[6];
  uint64_t address;
  uint64_t regionSize;
  uint64_t usableRegionSize;
  uint64_t pluggedSize;
  uint64_t requestedSize;
  uint32_t exhausted;
};
} // namespace

HotplugMemory::HotplugMemory(Memory &memory, std::function<void()> raise, uint64_t address,
                             uint64_t size)
    : Device(kHotplugMemory, kExhaustedFeature, 1, memory, std::move(raise)), address_(address),
      size_(size), plugged_(size / kBlock, false) {}

void HotplugMemory::request(uint64_t bytes) {
  bytes = std::min(bytes, size_) & ~(kPageBlock - 1);
  if (bytes == requested_) {
    return;
  }
  requested_ = bytes;
  if (running()) {
    changed();
  }
}

bool HotplugMemory::save(Saved &saved) {
  Device::save(saved);
  saved.put(address_).put(size_).put(requested_).put(pluggedBlocks_);
  // The blocks plugged, a bit each.
  std::vector<uint8_t> bits((plugged_.size() + 7) / 8);
  for (size_t block = 0; block < plugged_.size(); ++block) {
    if (plugged_[block]) {
      bits[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
    }
  }
  saved.bytes(bits.data(), bits.size());
  return true;
}

bool HotplugMemory::load(Loaded &loaded) {
  uint64_t address = 0, size = 0;
  if (!Device::load(loaded) || !loaded.get(address) || (address != address_) || !loaded.get(size) ||
      (size != size_) || !loaded.get(requested_) || !loaded.get(pluggedBlocks_)) {
    return false;
  }
  std::vector<uint8_t> bits((plugged_.size() + 7) / 8);
  if (!loaded.bytes(bits.data(), bits.size())) {
    return false;
  }
  for (size_t block = 0; block < plugged_.size(); ++block) {
    plugged_[block] = bits[block / 8] & (1u << (block % 8));
  }
  return true;
}

void HotplugMemory::reset() {
  // A driver starting again finds nothing plugged, as after UnplugAll.
  unplug(0, plugged_.size());
}

uint32_t HotplugMemory::configuration(uint64_t offset, unsigned size) {
  Configuration configuration = {};
  configuration.blockSize = kBlock;
  configuration.address = address_;
  configuration.regionSize = size_;
  configuration.usableRegionSize = size_;
  configuration.pluggedSize = plugged();
  configuration.requestedSize = requested_;
  return field(&configuration, sizeof(configuration), offset, size);
}

void HotplugMemory::configure(uint64_t offset, unsigned size, uint32_t) {
  if ((offset == offsetof(Configuration, exhausted)) && (size == 4) && exhausted) {
    exhausted();
  }
}

void HotplugMemory::notified(unsigned index) {
  auto &requests = queue(index);
  Chain chain;
  bool any = false;
  while (requests.take(memory_, chain)) {
    requests.give(memory_, chain.head, carry(chain));
    any = true;
  }
  if (any && requests.interrupts(memory_)) {
    used();
  }
}

uint32_t HotplugMemory::carry(Chain &chain) {
  Request request = {};
  Response response = {};
  if (chain.read(0, &request, sizeof(request)) < offsetof(Request, address)) {
    response.type = kError;
    return static_cast<uint32_t>(chain.write(0, &response, sizeof(response)));
  }
  auto offset = request.address - address_;
  auto first = offset / kBlock;
  uint64_t count = request.blocks;
  bool aligned = (request.address >= address_) && !(offset % kBlock);

  response.type = kError;
  switch (request.type) {
  case kPlug:
    if (!aligned || !count || !within(first, count)) {
      break;
    }
    if (std::any_of(plugged_.begin() + static_cast<ptrdiff_t>(first),
                    plugged_.begin() + static_cast<ptrdiff_t>(first + count),
                    [](bool each) { return each; })) {
      break;
    }
    // Nothing past what is asked for.
    if ((pluggedBlocks_ + count) * kBlock > requested_) {
      response.type = kNack;
      break;
    }
    std::fill_n(plugged_.begin() + static_cast<ptrdiff_t>(first), count, true);
    pluggedBlocks_ += count;
    response.type = kAck;
    break;
  case kUnplug:
    if (!aligned || !count || !within(first, count)) {
      break;
    }
    if (!std::all_of(plugged_.begin() + static_cast<ptrdiff_t>(first),
                     plugged_.begin() + static_cast<ptrdiff_t>(first + count),
                     [](bool each) { return each; })) {
      break;
    }
    unplug(first, count);
    response.type = kAck;
    break;
  case kUnplugAll:
    unplug(0, plugged_.size());
    response.type = kAck;
    break;
  case kState: {
    if (!aligned || !count || !within(first, count)) {
      break;
    }
    auto found = std::count(plugged_.begin() + static_cast<ptrdiff_t>(first),
                            plugged_.begin() + static_cast<ptrdiff_t>(first + count), true);
    response.state = !found                                    ? kUnplugged
                     : (static_cast<uint64_t>(found) == count) ? kPlugged
                                                               : kMixed;
    response.type = kAck;
    break;
  }
  default:
    break;
  }
  if (response.type == kError) {
    base::logWarning("Linux sent a memory request the device cannot carry out (type %u).",
                     static_cast<unsigned>(request.type));
  }
  return static_cast<uint32_t>(chain.write(0, &response, sizeof(response)));
}

bool HotplugMemory::within(uint64_t first, uint64_t count) const {
  return (first < plugged_.size()) && (count <= plugged_.size() - first);
}

void HotplugMemory::unplug(uint64_t first, uint64_t count) {
  // Runs of plugged blocks are discarded at once.
  uint64_t run = 0;
  auto flush = [&](uint64_t end) {
    if (run) {
      auto start = address_ + (end - run) * kBlock;
      if (auto *at = memory_.at(start, run * kBlock)) {
        (void)memory_.discard(at, run * kBlock);
      }
    }
    run = 0;
  };
  for (auto block = first; block < first + count; ++block) {
    if (plugged_[block]) {
      plugged_[block] = false;
      --pluggedBlocks_;
      ++run;
    } else {
      flush(block);
    }
  }
  flush(first + count);
}
} // namespace desktop::vms::worker::virtio
