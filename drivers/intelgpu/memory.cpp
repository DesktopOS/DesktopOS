/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU memory and the GGTT
 *   Desktop Drivers
 **********************************************************/
#include "memory.h"

#include <atomic>
#include <base/log.h>
#include <exception>

namespace desktop::intel_gpu {
namespace {
constexpr size_t kPage = 0x1000;

// GGTT entries for system memory: present, and PAT index 2 in the two PAT bits a GGTT entry has
// from graphics 12.70 (xelpg_ggtt_pte_flags).
constexpr uint64_t kPresent = 1u << 0;
constexpr uint64_t kPat1 = uint64_t{1} << 53;
constexpr uint64_t kSystemFlags = kPresent | kPat1;

// GFX_FLSH_CNTL, which empties the write buffer GGTT updates pass through.
constexpr uint32_t kGfxFlush = 0x101008;
constexpr uint32_t kGfxFlushEnable = 1u << 0;
} // namespace

std::optional<uint32_t> Ggtt::reserve(size_t size) {
  size = (size + kPage - 1) & ~(kPage - 1);
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    if (it->second < size) {
      continue;
    }
    auto address = it->first;
    auto left = it->second - static_cast<uint32_t>(size);
    free_.erase(it);
    if (left) {
      free_.emplace(address + static_cast<uint32_t>(size), left);
    }
    return address;
  }
  return std::nullopt;
}

void Ggtt::release(uint32_t address, size_t size) {
  size = (size + kPage - 1) & ~(kPage - 1);
  auto [it, inserted] = free_.emplace(address, static_cast<uint32_t>(size));
  if (!inserted) {
    return;
  }
  auto next = std::next(it);
  if ((next != free_.end()) && (it->first + it->second == next->first)) {
    it->second += next->second;
    free_.erase(next);
  }
  if (it != free_.begin()) {
    auto previous = std::prev(it);
    if (previous->first + previous->second == it->first) {
      previous->second += it->second;
      free_.erase(it);
    }
  }
}

void Ggtt::map(uint32_t address, const std::vector<uint64_t> &pages) {
  // The processor's writes to the buffer before the entries that let the GPU see it.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  for (size_t page = 0; page < pages.size(); ++page) {
    mmio_.write64(reg::kGgtt + static_cast<uint32_t>((address / kPage + page) * 8),
                  pages[page] | kSystemFlags);
  }
  flush();
}

void Ggtt::unmap(uint32_t address, size_t size) {
  for (size_t page = 0; page < (size + kPage - 1) / kPage; ++page) {
    mmio_.write64(reg::kGgtt + static_cast<uint32_t>((address / kPage + page) * 8), 0);
  }
  flush();
}

// ggtt_flush, then each GT's TLB, as xe_ggtt_invalidate does.
void Ggtt::flush() {
  mmio_.write(kGfxFlush, kGfxFlushEnable);
  (void)mmio_.read(kGfxFlush);
  for (auto &invalidate : invalidators_) {
    invalidate();
  }
}

std::unique_ptr<Buffer> Memory::allocate(size_t size, const char *name) {
  size = (size + kPage - 1) & ~(kPage - 1);
  auto buffer = std::make_unique<Buffer>();
  buffer->size_ = size;
  buffer->addresses_.resize(size / kPage);
  try {
    buffer->pages_ = device_.allocate(size, 0, buffer->addresses_.data());
    buffer->mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    buffer->bytes_ = reinterpret_cast<uint8_t *>(
        buffer->mapping_.map(buffer->pages_, size, MemoryPermissions::kReadWrite,
                             MemoryCache::kWriteBack, 0, buffer->mapping_.start()));
  } catch (const std::exception &thrown) {
    base::logError("Could not allocate %zu KiB for the GPU's %s: %s.", size >> 10, name,
                   thrown.what());
    return nullptr;
  }
  auto ggtt = ggtt_.reserve(size);
  if (!ggtt) {
    base::logError("The GGTT has no room for the GPU's %s (%zu KiB).", name, size >> 10);
    return nullptr;
  }
  buffer->ggtt_ = *ggtt;
  ggtt_.map(*ggtt, buffer->addresses_);
  return buffer;
}
} // namespace desktop::intel_gpu
