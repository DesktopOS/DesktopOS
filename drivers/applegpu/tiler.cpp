/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What an Apple GPU's tiler writes
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "tiler.h"

#include "gpu.h"

#include <algorithm>
#include <base/error.h>

namespace desktop::apple_gpu {
namespace {
constexpr unsigned kTilerPageShift = 15;
constexpr size_t kPagesPerBlock = 4;
constexpr size_t kBlock = kPagesPerBlock << kTilerPageShift;

// The largest buffer, and the largest the firmware is to use before it draws a part of the scene to
// have the memory back.
constexpr size_t kLargest = 862322688;
constexpr size_t kMostBlocks = kLargest / kBlock;
constexpr size_t kMostBlocksInMemory = kLargest / 3 / kBlock;

// What a buffer starts with.
constexpr size_t kFirstBlocks = 8;

// What the GPU saves of a scene it puts aside for another, for each cluster.
constexpr size_t kPreemptSizes[] = {0x540, 0x280, 0x20};

// How a scene is divided among clusters.
constexpr size_t kSplits = 16;
constexpr size_t kClusterBlock = 0x44;
constexpr size_t kClusterSizes[] = {0xc0 * 8, 0x280 * 8, 0x30 * 16};

constexpr size_t aligned(size_t size, size_t to) { return (size + to - 1) / to * to; }
} // namespace

std::optional<TilerSlots::Taken> TilerSlots::take(TilerMemory &owner,
                                                  std::optional<uint32_t> last) {
  Slot *found = nullptr;
  if (last && (slots_[*last].owner == &owner)) {
    found = &slots_[*last];
  } else {
    for (auto &slot : slots_) {
      if (!slot.busy && (!found || (slot.used < found->used))) {
        found = &slot;
      }
    }
  }
  if (!found) {
    return std::nullopt;
  }
  auto changed = found->owner != &owner;
  *found = {.owner = &owner, .busy = true, .used = ++uses_};
  return Taken{static_cast<uint32_t>(found - slots_.data()), changed};
}

void TilerSlots::forget(const TilerMemory &owner) {
  for (auto &slot : slots_) {
    if (slot.owner == &owner) {
      slot.owner = nullptr;
      slot.busy = false;
    }
  }
}

Scene::Scene(Gpu &gpu, TilerMemory &tiler, Heap &memory, const Tiling &tiling) : tiler_(tiler) {
  auto clusters = gpu.identity().clusters;
  user_ = memory.allocate((clusters > 1) ? 0x10080 : 0x80);
  heap_ = memory.allocate(kLayers + tiling.layersSize);
  tilemap_ = memory.allocate(tiling.tilemapSize);

  size_t size = 0;
  for (size_t i = 0; i < preemptAt_.size(); ++i) {
    preemptAt_[i] = size;
    size += kPreemptSizes[i] * ((clusters > 1) ? clusters + 1 : 1);
  }
  preempt_ = memory.allocate(size);
  parameterTable_ = tiler.parameterTable(tiling.parameterTableSize);

  if (clusters > 1) {
    clusterTilemaps_ = memory.allocate(kSplits * tiling.tilemapSize);
    size = tiling.layersSize * kSplits;
    clusterAt_[0] = size;
    size += aligned(tiling.clusterBlocks * kClusterBlock, 0x80);
    for (size_t i = 0; i < std::size(kClusterSizes); ++i) {
      clusterAt_[i + 1] = size;
      size += aligned(kClusterSizes[i], 0x80);
    }
    cluster_ = memory.allocate(size);
  }

  object_ = gpu.heaps().shared.allocate(sizeof(firmware::Scene));
  auto &scene = object_.as<firmware::Scene>();
  scene.userBuffer = user_.address();
  scene.statistics = tiler.statistics_.address();
  tiler.enter(*this);
}

Scene::~Scene() { tiler_.leave(); }

uint64_t Scene::buffer() const { return tiler_.info_.address(); }
uint64_t Scene::kernelBuffer() const { return tiler_.kernel_.address(); }
uint64_t Scene::parameterTable() const { return parameterTable_->address(); }

TilerMemory::TilerMemory(Gpu &gpu, Heap &memory, Heap &shared)
    : gpu_(gpu), memory_(memory), shared_(shared),
      control_(gpu.heaps().shared.allocate(sizeof(firmware::TilerBlocks))),
      counter_(gpu.heaps().shared.allocate(sizeof(firmware::TilerCounter))),
      pages_(shared.allocate(kMostBlocks * kPagesPerBlock * sizeof(uint32_t))),
      list_(shared.allocate(kMostBlocks * 2 * sizeof(uint32_t))),
      info_(gpu.heaps().own.allocate(sizeof(firmware::TilerBuffer))),
      kernel_(gpu.heaps().shared.allocate(0x40)),
      statistics_(gpu.heaps().shared.allocate(sizeof(firmware::TilerStatistics))) {
  statistics_.as<firmware::TilerStatistics>().reset = 1;
  auto &info = info_.as<firmware::TilerBuffer>();
  info.currentId = -1;
  info.pageList = pages_.address();
  info.pageListSize = kMostBlocks * kPagesPerBlock * sizeof(uint32_t);
  info.maxBlocks = kMostBlocks;
  info.blockList = list_.address();
  info.blockControl = control_.address();
  info.blockSize = kBlock;
  info.counter = counter_.address();
  info.unknown80 = 1;
  info.maxPages = kMostBlocks * kPagesPerBlock;
  info.maxPagesInMemory = kMostBlocksInMemory * kPagesPerBlock;
  grow(kFirstBlocks);
}

TilerMemory::~TilerMemory() { gpu_.tilerSlots().forget(*this); }

bool TilerMemory::ready() {
  if (!place_) {
    place_ = gpu_.tilerSlots().take(*this, last_);
  }
  return place_.has_value();
}

void TilerMemory::enter(Scene &scene) {
  scene.slot_ = place_->slot;
  scene.rebind_ = place_->changed;
  place_->changed = false;
  last_ = place_->slot;
  ++scenes_;
}

void TilerMemory::leave() {
  --scenes_;
  relax();
}

// The place says whether the firmware has to be given the buffer, which the next to take it asks
// again, so one that was never told of it is forgotten.
void TilerMemory::relax() {
  if (scenes_ || !place_) {
    return;
  }
  if (place_->changed) {
    gpu_.tilerSlots().forget(*this);
  } else {
    gpu_.tilerSlots().release(place_->slot);
  }
  place_.reset();
}

// The firmware writes down the most pages a scene has used.
bool TilerMemory::fit() {
  auto &statistics = statistics_.as<firmware::TilerStatistics>();
  size_t used = load(statistics.maxPages);
  store<uint32_t>(statistics.reset, 1);
  auto blocks = [&](size_t times) {
    return std::min((used * times + kPagesPerBlock - 1) / kPagesPerBlock, kMostBlocksInMemory);
  };
  return (blocks(2) > blocks_.size()) && grow(blocks(3));
}

bool TilerMemory::grow(size_t blocks) {
  auto before = blocks_.size();
  if (blocks <= before) {
    return false;
  }
  if (blocks > kMostBlocks) {
    base::raise(SystemCallError::kNoMemory);
  }
  std::vector<Block> more;
  more.reserve(blocks - before);
  while (before + more.size() < blocks) {
    more.push_back(memory_.allocate(kBlock));
  }
  blocks_.reserve(blocks);
  auto *list = reinterpret_cast<uint32_t *>(list_.bytes());
  auto *pages = reinterpret_cast<uint32_t *>(pages_.bytes());
  for (auto &block : more) {
    auto at = blocks_.size();
    auto page = static_cast<uint32_t>(block.address() >> kTilerPageShift);
    list[2 * at] = page;
    for (uint32_t i = 0; i < kPagesPerBlock; ++i) {
      pages[at * kPagesPerBlock + i] = page + i;
    }
    blocks_.push_back(std::move(block));
  }
  sync();
  auto count = static_cast<uint32_t>(blocks);
  auto &control = control_.as<firmware::TilerBlocks>();
  store(control.total, count);
  store(control.writeAt, count);

  // While no scene is using the buffer this is the driver's, and after that the firmware's.
  if (!scenes_) {
    auto &info = info_.as<firmware::TilerBuffer>();
    store<uint32_t>(info.pageCount, count * kPagesPerBlock);
    store(info.blockCount, count);
    store<uint32_t>(info.lastPage, count * kPagesPerBlock - 1);
  }
  sync();
  return true;
}

// Scenes that follow one another use the same, while it is large enough.
std::shared_ptr<Block> TilerMemory::parameterTable(size_t size) {
  if (!parameters_ || (parameters_->size() < size)) {
    parameters_ = std::make_shared<Block>(shared_.allocate(wholePages(size)));
  }
  return parameters_;
}
} // namespace desktop::apple_gpu
