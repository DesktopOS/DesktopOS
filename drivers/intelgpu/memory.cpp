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

// GGTT entries for system memory: present, and PAT index 2 (or 3, uncached) in the two PAT bits a
// GGTT entry has from graphics 12.70 (xelpg_ggtt_pte_flags). The GPU does not snoop the processor's
// caches for uncached pages, so the processor writes such a buffer back, or invalidates it, around
// the GPU's use.
constexpr uint64_t kPresent = 1u << 0;
constexpr uint64_t kPat0 = uint64_t{1} << 52;
constexpr uint64_t kPat1 = uint64_t{1} << 53;
constexpr uint64_t kSystemFlags = kPresent | kPat1;
constexpr uint64_t kUncachedFlags = kPresent | kPat1 | kPat0;
constexpr size_t kCacheLine = 64;

// GFX_FLSH_CNTL, which empties the write buffer GGTT updates pass through.
constexpr uint32_t kGfxFlush = 0x101008;
constexpr uint32_t kGfxFlushEnable = 1u << 0;
} // namespace

// CLFLUSH each line, which user code may, then wait for them to leave, as the kernel's
// writeBackToMemory does. The cacheWriteback system call does nothing on x86, whose other devices
// all snoop.
void writeBack(const void *start, size_t size) {
  auto first = reinterpret_cast<uintptr_t>(start) & ~(kCacheLine - 1);
  auto end = reinterpret_cast<uintptr_t>(start) + size;
  for (auto line = first; line < end; line += kCacheLine) {
    asm volatile("clflush %0" ::"m"(*reinterpret_cast<const char *>(line)) : "memory");
  }
  asm volatile("mfence" ::: "memory");
}

// Out of the GGTT first, then the client's view revoked and the driver's mapping gone, and then the
// device told it is done with the pages, which are freed once nothing else holds them.
Buffer::~Buffer() {
  if (owner_) {
    owner_->unmap(ggtt_, size_);
    owner_->release(ggtt_, size_);
  }
  try {
    base::Pageset revoking;
    if (revocable_ && pages_.valid()) {
      revoking = pages_.duplicate(PagesetRights::kRevoke);
    }
    mapping_ = {};
    if (revoking.valid()) {
      revoking.revoke();
    }
    if (device_.valid() && pages_.valid()) {
      device_.unmap(pages_.handle());
    }
  } catch (const std::exception &) {
  }
}

std::optional<uint32_t> Ggtt::reserve(size_t size, uint32_t alignment) {
  size = (size + kPage - 1) & ~(kPage - 1);
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    auto start = it->first;
    auto end = uint64_t{start} + it->second;
    auto address = (uint64_t{start} + alignment - 1) / alignment * alignment;
    if (address + size > end) {
      continue;
    }
    // What is left before and after the range stays free.
    free_.erase(it);
    if (address > start) {
      free_.emplace(start, static_cast<uint32_t>(address - start));
    }
    if (address + size < end) {
      free_.emplace(static_cast<uint32_t>(address + size),
                    static_cast<uint32_t>(end - address - size));
    }
    return static_cast<uint32_t>(address);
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

uint64_t Ggtt::entry(uint64_t page, bool uncached) {
  return page | (uncached ? kUncachedFlags : kSystemFlags);
}

void Ggtt::map(uint32_t address, const std::vector<uint64_t> &pages, bool uncached) {
  // The processor's writes to the buffer before the entries that let the GPU see it.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  for (size_t page = 0; page < pages.size(); ++page) {
    mmio_.write64(reg::kGgtt + static_cast<uint32_t>((address / kPage + page) * 8),
                  entry(pages[page], uncached));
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
    buffer->device_ = device_;
  } catch (const std::exception &thrown) {
    base::logError("Could not allocate %zu KiB for the GPU's %s: %s.", size >> 10, name,
                   thrown.what());
    return nullptr;
  }
  return place(std::move(buffer), name, false);
}

std::unique_ptr<Buffer> Memory::allocateContiguous(size_t size, const char *name, bool uncached) {
  size = (size + kPage - 1) & ~(kPage - 1);
  auto buffer = std::make_unique<Buffer>();
  buffer->size_ = size;
  buffer->addresses_.resize(size / kPage);
  try {
    uint64_t address = 0;
    buffer->pages_ = device_.allocateContiguous(size, 0, address);
    buffer->device_ = device_;
    for (size_t page = 0; page < buffer->addresses_.size(); ++page) {
      buffer->addresses_[page] = address + page * kPage;
    }
  } catch (const std::exception &thrown) {
    base::logError("Could not allocate %zu KiB of contiguous memory for the GPU's %s: %s.",
                   size >> 10, name, thrown.what());
    return nullptr;
  }
  return place(std::move(buffer), name, uncached);
}

std::unique_ptr<Buffer> Memory::allocateClient(size_t size, const base::Process *payer) {
  size = (size + kPage - 1) & ~(kPage - 1);
  auto buffer = std::make_unique<Buffer>();
  buffer->size_ = size;
  buffer->addresses_.resize(size / kPage);
  try {
    // Device memory comes zeroed.
    buffer->pages_ = device_.allocate(size, 0, buffer->addresses_.data(), kPagesetRevocable);
    buffer->device_ = device_;
    buffer->revocable_ = true;
    if (payer) {
      buffer->pages_.charge(payer->handle());
    }
  } catch (const std::exception &thrown) {
    base::logWarning("Could not allocate %zu KiB for a GPU client: %s.", size >> 10, thrown.what());
    return nullptr;
  }
  return buffer;
}

std::unique_ptr<Buffer> Memory::allocatePages(size_t size, const char *name) {
  size = (size + kPage - 1) & ~(kPage - 1);
  auto buffer = std::make_unique<Buffer>();
  buffer->size_ = size;
  buffer->addresses_.resize(size / kPage);
  try {
    buffer->pages_ = device_.allocate(size, 0, buffer->addresses_.data());
    buffer->device_ = device_;
  } catch (const std::exception &thrown) {
    base::logError("Could not allocate %zu KiB for the GPU's %s: %s.", size >> 10, name,
                   thrown.what());
    return nullptr;
  }
  return place(std::move(buffer), name, false, false);
}

// Maps a buffer's pages into the driver, write-back (the kernel maps the machine's memory no other
// way), and into the GGTT unless `ggtt` is false.
std::unique_ptr<Buffer> Memory::place(std::unique_ptr<Buffer> buffer, const char *name,
                                      bool uncached, bool ggtt) {
  try {
    buffer->mapping_ = base::Vmar::reserve(kCurrentAddressSpace, buffer->size_);
    buffer->bytes_ = reinterpret_cast<uint8_t *>(
        buffer->mapping_.map(buffer->pages_, buffer->size_, MemoryPermissions::kReadWrite,
                             MemoryCache::kWriteBack, 0, buffer->mapping_.start()));
  } catch (const std::exception &thrown) {
    base::logError("Could not map the GPU's %s: %s.", name, thrown.what());
    return nullptr;
  }
  if (!ggtt) {
    return buffer;
  }
  auto address = ggtt_.reserve(buffer->size_);
  if (!address) {
    base::logError("The GGTT has no room for the GPU's %s (%zu KiB).", name, buffer->size_ >> 10);
    return nullptr;
  }
  buffer->ggtt_ = *address;
  buffer->owner_ = &ggtt_;
  ggtt_.map(*address, buffer->addresses_, uncached);
  return buffer;
}
} // namespace desktop::intel_gpu
