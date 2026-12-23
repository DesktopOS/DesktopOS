/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A buffer of the test GPU's
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"

#include <base/pageset.h>
#include <base/vmar.h>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>

namespace desktop::testgpu {
// The memory one context may have, which is also the largest buffer.
constexpr uint64_t kMostMemory = uint64_t{2048} << 20;

// A buffer's memory, held by every context it is a resource of, by the channels that keep it and by
// the mappings of it. Its clients' views end with it.
struct Memory : gpuservice::BackendMemory {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *bytes = nullptr;
  uint64_t size = 0;
  // Who mapped it first for Intel's GPU, and whether as compressed memory, which every other
  // mapping has to agree with.
  std::string mapper;
  bool compressed = false;
  bool warned = false;

  static std::shared_ptr<Memory> create(uint64_t size, const gpuservice::Payer &payer) {
    auto memory = std::make_shared<Memory>();
    try {
      memory->size = size;
      memory->pages = base::PagesetRef::create(static_cast<size_t>(size), kPagesetRevocable);
      gpuservice::charge(memory->pages, payer);
      memory->pages.alloc(0, static_cast<size_t>(size));
      memory->mapping = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(size));
      memory->bytes = reinterpret_cast<uint8_t *>(memory->mapping.map(
          memory->pages, static_cast<size_t>(size), MemoryPermissions::kReadWrite,
          MemoryCache::kWriteBack, 0, memory->mapping.start()));
    } catch (const std::exception &) {
      return nullptr;
    }
    return memory;
  }

  ~Memory() override {
    mapping = {};
    if (pages.valid()) {
      pages.revoke();
    }
  }
};
} // namespace desktop::testgpu
