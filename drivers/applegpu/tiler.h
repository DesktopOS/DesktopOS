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
#pragma once
#include "jobs.h"
#include "memory.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::apple_gpu {
class Gpu;
class TilerMemory;

// How a scene is cut into tiles, and how much the tiler needs for it.
struct Tiling {
  uint32_t tilesX = 0;
  uint32_t tilesY = 0;
  uint32_t utileWidth = 0;
  uint32_t utileHeight = 0;
  uint32_t tilesPerMtileX = 0;
  uint32_t tilesPerMtileY = 0;
  uint32_t utilesPerMtileX = 0;
  uint32_t utilesPerMtileY = 0;
  size_t tilemapSize = 0;
  size_t parameterTableSize = 0;
  uint32_t clusterStride = 0;
  uint32_t clusterBlocks = 0;
  size_t layersSize = 0;
  size_t blocks = 0;
  firmware::TilingParameters parameters{};
};

// The places the firmware has for tiler buffers. One that is not in use keeps its place until
// another needs it.
class TilerSlots {
public:
  static constexpr uint32_t kSlots = 127;

  struct Taken {
    uint32_t slot;
    bool changed; // whether the firmware has another's there, or none
  };
  std::optional<Taken> take(TilerMemory &owner, std::optional<uint32_t> last);
  void release(uint32_t slot) { slots_[slot].busy = false; }
  void forget(const TilerMemory &owner);
  TilerMemory *owner(uint32_t slot) const {
    return ((slot < kSlots) && slots_[slot].busy) ? slots_[slot].owner : nullptr;
  }

private:
  struct Slot {
    TilerMemory *owner = nullptr;
    bool busy = false;
    uint64_t used = 0;
  };
  std::array<Slot, kSlots> slots_;
  uint64_t uses_ = 0;
};

// What the tiler makes of one scene's geometry, apart from what goes in the buffer. It outlives
// neither its queue nor the buffer.
class Scene {
public:
  Scene(Gpu &gpu, TilerMemory &tiler, Heap &memory, const Tiling &tiling);
  ~Scene();
  Scene(const Scene &) = delete;
  Scene &operator=(const Scene &) = delete;

  uint32_t slot() const { return slot_; }
  // Whether the firmware has to be given the buffer before this.
  bool rebind() const { return rebind_; }

  uint64_t address() const { return object_.address(); }
  uint64_t buffer() const;
  uint64_t kernelBuffer() const;
  uint64_t heap() const { return heap_.address(); }
  uint64_t layers() const { return heap_.address() + kLayers; }
  uint64_t tilemap() const { return tilemap_.address(); }
  uint64_t parameterTable() const;
  uint64_t preempt(size_t which) const { return preempt_.address() + preemptAt_[which]; }

  // What the clusters share, which is zero on a GPU with one.
  uint64_t clusterTilemaps() const { return clusterTilemaps_.address(); }
  uint64_t clusterLayers() const { return cluster_.address(); }
  uint64_t cluster(size_t which) const {
    return cluster_ ? cluster_.address() + clusterAt_[which] : 0;
  }

private:
  friend class TilerMemory;
  static constexpr size_t kLayers = 0x200;

  TilerMemory &tiler_;
  Block object_;
  Block user_;
  Block heap_;
  Block tilemap_;
  Block preempt_;
  Block clusterTilemaps_;
  Block cluster_;
  std::shared_ptr<Block> parameterTable_;
  std::array<uint64_t, 3> preemptAt_{};
  std::array<uint64_t, 4> clusterAt_{};
  uint32_t slot_ = 0;
  bool rebind_ = false;
};

// The buffer the scenes of a queue share, which grows with what they turn out to need.
class TilerMemory {
public:
  // `memory` is the client's for the GPU, and `shared` what the firmware reads too.
  TilerMemory(Gpu &gpu, Heap &memory, Heap &shared);
  ~TilerMemory();
  TilerMemory(const TilerMemory &) = delete;
  TilerMemory &operator=(const TilerMemory &) = delete;

  uint64_t address() const { return info_.address(); }
  uint32_t blocks() const { return static_cast<uint32_t>(blocks_.size()); }

  // Whether a scene can start: the buffer has a place, or one is free.
  bool ready();
  // Lets the place go again if no scene uses it.
  void relax();

  // Makes the buffer large enough for what the last scenes needed, or for `blocks`. True if it
  // grew. Throws for want of memory, or past its largest.
  bool fit();
  bool grow(size_t blocks);

  // Counts a scene that starts.
  void count() { ++counter_.as<firmware::TilerCounter>().count; }

private:
  friend class Scene;
  void enter(Scene &scene);
  void leave();
  std::shared_ptr<Block> parameterTable(size_t size);

  Gpu &gpu_;
  Heap &memory_;
  Heap &shared_;
  Block control_;
  Block counter_;
  Block pages_;
  Block list_;
  Block info_;
  Block kernel_;
  Block statistics_;
  std::vector<Block> blocks_;
  std::shared_ptr<Block> parameters_;
  std::optional<TilerSlots::Taken> place_;
  std::optional<uint32_t> last_;
  size_t scenes_ = 0;
};
} // namespace desktop::apple_gpu
