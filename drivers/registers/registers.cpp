/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Register windows
 *   Desktop Drivers
 **********************************************************/
#include "registers.h"

#include <utility>

namespace desktop::drivers {
namespace {
constexpr size_t kPageSize = 0x1000;

base::Async<Registers> mapped(rpc::DeviceManager::Client &manager, uint32_t index,
                              MemoryCache cache) {
  auto request = manager.regionRequest();
  request.setIndex(index);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return Registers();
  }
  co_return Registers(base::Pageset(answer.handles.pages.release()), answer.results().getOffset(),
                      answer.results().getSize(), cache);
}
} // namespace

Registers::Registers(base::Pageset pages, uint64_t offset, uint64_t size, MemoryCache cache)
    : pages_(std::move(pages)), size_(static_cast<size_t>(size)) {
  auto extent = (static_cast<size_t>(offset + size) + kPageSize - 1) & ~(kPageSize - 1);
  mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
  base_ = reinterpret_cast<volatile uint8_t *>(mapping_.map(
              pages_, extent, MemoryPermissions::kReadWrite, cache, 0, mapping_.start())) +
          offset;
}

base::Async<Registers> window(rpc::DeviceManager::Client &manager, uint32_t index) {
  return mapped(manager, index, MemoryCache::kStrongUncacheable);
}

base::Async<Registers> memory(rpc::DeviceManager::Client &manager, uint32_t index) {
  return mapped(manager, index, MemoryCache::kWriteBack);
}
} // namespace desktop::drivers
