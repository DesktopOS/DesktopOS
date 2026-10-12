/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU contexts
 *   Desktop Drivers
 **********************************************************/
#include "context.h"

#include <algorithm>
#include <base/process.h>
#include <base/system/futex.h>
#include <cstring>
#include <exception>
#include <limits>

namespace desktop::amdgpu {
namespace {

constexpr uint32_t kProcessVmids = 16;

uint64_t alignUp(uint64_t value, uint64_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

// Every context's table generations come from here, so none repeats.
uint64_t lastGeneration = 0;
} // namespace

std::optional<uint32_t> VmidPool::take() {
  for (uint32_t vmid = 1; vmid < kProcessVmids; ++vmid) {
    if (!(used_ & (1u << vmid))) {
      used_ |= 1u << vmid;
      return vmid;
    }
  }
  return std::nullopt;
}

void VmidPool::give(uint32_t vmid) { used_ &= ~(1u << vmid); }

Context::Context(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids, const Limits &limits)
    : hub_(hub), heap_(heap), vmids_(vmids), limits_(limits), tables_(heap) {
  changed();
}

void Context::changed() { generation_ = ++lastGeneration; }

std::unique_ptr<Context> Context::create(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids,
                                         const Limits &limits, const char *&reason) {
  std::unique_ptr<Context> context(new Context(hub, heap, vmids, limits));
  if (!context->tables_.valid()) {
    reason = "the frame buffer heap has no page for its root table";
    return nullptr;
  }
  try {
    constexpr size_t kPage = PageTables::kPageSize;
    context->progressPages_ = base::PagesetRef::create(kPage);
    context->progressPages_.alloc(0, kPage);
    context->progressMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kPage);
    context->progress_ = reinterpret_cast<desktop_gpu_progress *>(context->progressMapping_.map(
        context->progressPages_, kPage, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
        context->progressMapping_.start()));
    memset(context->progress_, 0, kPage);
  } catch (const std::exception &) {
    reason = "there is no memory for its progress page";
    return nullptr;
  }

  auto vmid = vmids.take();
  if (!vmid) {
    reason = "every VMID is in use";
    return nullptr;
  }

  context->vmid_ = *vmid;
  hub.enableContext(context->vmid_, context->tables_.root());
  if (!context->flush()) {
    reason = "the hub did not acknowledge the VMID's flush";
    return nullptr;
  }
  return context;
}

Buffer::~Buffer() {
  if (heap_ == Heap::kVram) {
    if (vramHeap_) {
      vramHeap_->free(vram_);
    }
    return;
  }

  // The pages are every client's view too. They are revoked once the driver's own mapping has gone.
  try {
    base::Pageset revoking;
    if (pages_.valid()) {
      revoking = pages_.duplicate(PagesetRights::kRevoke);
    }
    mapping_ = {};
    pages_ = {};
    if (revoking.valid()) {
      revoking.revoke();
    }
  } catch (const std::exception &) {
  }
}

Context::~Context() {
  if (vmid_) {
    hub_.disableContext(vmid_);
    (void)hub_.flush(vmid_);
    vmids_.give(vmid_);
  }
}

Buffer *Context::allocate(Buffer::Heap heap, size_t size, size_t alignment) {
  if (!size) {
    return nullptr;
  }
  size = alignUp(size, PageTables::kPageSize);
  auto &used = (heap == Buffer::Heap::kVram) ? vramUsed_ : gttUsed_;
  auto limit = (heap == Buffer::Heap::kVram) ? limits_.vram : limits_.gtt;
  if ((size > limit) || (used > limit - size)) {
    return nullptr;
  }

  auto buffer = std::make_shared<Buffer>();
  buffer->heap_ = heap;
  buffer->size_ = size;
  if (heap == Buffer::Heap::kVram) {
    auto range = heap_.allocate(size, std::max<size_t>(alignment, PageTables::kPageSize));
    if (!range) {
      return nullptr;
    }
    memset(const_cast<uint8_t *>(range->cpu), 0, size);
    publish();
    buffer->vramHeap_ = &heap_;
    buffer->vram_ = *range;
    buffer->cpu_ = range->cpu;
  } else {
    // Scatter pages are resident at fixed addresses for their lifetime, and come zeroed.
    try {
      std::vector<uintptr_t> addresses(size / PageTables::kPageSize);
      buffer->pages_ = base::PagesetRef::createScatter(base::systemHandle(), size, 0,
                                                       addresses.data(), kPagesetRevocable);
      buffer->frames_.assign(addresses.begin(), addresses.end());
      buffer->mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
      buffer->cpu_ = reinterpret_cast<volatile uint8_t *>(
          buffer->mapping_.map(buffer->pages_, size, MemoryPermissions::kReadWrite,
                               MemoryCache::kWriteBack, 0, buffer->mapping_.start()));
    } catch (const std::exception &) {
      return nullptr;
    }
  }

  used += size;
  buffers_.push_back({std::move(buffer), true});
  return buffers_.back().buffer.get();
}

std::shared_ptr<Buffer> Context::share(const Buffer *buffer) const {
  auto found = std::find_if(buffers_.begin(), buffers_.end(),
                            [buffer](const Held &held) { return held.buffer.get() == buffer; });
  return (found == buffers_.end()) ? nullptr : found->buffer;
}

Buffer *Context::adopt(std::shared_ptr<Buffer> buffer) {
  auto *adopted = buffer.get();
  buffers_.push_back({std::move(buffer), false});
  return adopted;
}

size_t Context::unmapAll(const Buffer &buffer) {
  std::vector<Mapping> gone;
  for (const auto &mapping : mappings_) {
    if (mapping.buffer == &buffer) {
      gone.push_back(mapping);
    }
  }
  for (const auto &mapping : gone) {
    unmap(mapping.address, mapping.size);
  }
  return gone.size();
}

bool Context::unmap(uint64_t address, const Buffer &buffer) {
  auto found = std::find_if(mappings_.begin(), mappings_.end(), [&](const Mapping &mapping) {
    return (mapping.address == address) && (mapping.buffer == &buffer);
  });
  if (found == mappings_.end()) {
    return false;
  }
  unmap(found->address, found->size);
  return true;
}

void Context::release(Buffer *buffer) {
  // The GPU must not reach the memory through a stale translation once it is reused.
  if (unmapAll(*buffer)) {
    (void)flush();
  }

  auto found = std::find_if(buffers_.begin(), buffers_.end(),
                            [buffer](const Held &held) { return held.buffer.get() == buffer; });
  if (found == buffers_.end()) {
    return;
  }
  if (found->allocated) {
    (buffer->heap_ == Buffer::Heap::kVram ? vramUsed_ : gttUsed_) -= buffer->size_;
  }
  buffers_.erase(found);
}

bool Context::map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
                  uint64_t flags) {
  constexpr auto kPage = PageTables::kPageSize;
  if ((address % kPage) || (offset % kPage) || (size % kPage) || !size || (offset > buffer.size_) ||
      (size > buffer.size_ - offset)) {
    return false;
  }
  auto overlaps = std::any_of(mappings_.begin(), mappings_.end(), [&](const Mapping &mapping) {
    return (address < mapping.address + mapping.size) && (mapping.address < address + size);
  });
  if (overlaps) {
    return false;
  }

  bool mapped = false;
  if (buffer.heap_ == Buffer::Heap::kVram) {
    auto pages = buffer.vram_;
    pages.physical += offset;
    pages.size = size;
    mapped = tables_.map(address, pages, flags ? flags : PageTables::kReadWrite);
  } else {
    mapped = tables_.map(
        address, std::span<const uint64_t>(buffer.frames_).subspan(offset / kPage, size / kPage),
        flags ? flags : PageTables::kSystemReadWrite);
  }
  if (mapped) {
    mappings_.push_back({address, size, &buffer, offset});
  }
  changed();
  return mapped;
}

void Context::unmap(uint64_t address, uint64_t size) {
  tables_.unmap(address, size);
  changed();
  std::erase_if(mappings_, [&](const Mapping &mapping) {
    return (mapping.address >= address) && (mapping.address + mapping.size <= address + size);
  });
}

bool Context::flush() { return hub_.flush(vmid_); }

bool Context::mapped(uint64_t address, uint64_t size) const {
  return std::any_of(mappings_.begin(), mappings_.end(), [&](const Mapping &mapping) {
    return (address >= mapping.address) && (size <= mapping.size) &&
           (address - mapping.address <= mapping.size - size);
  });
}

bool Context::read(uint64_t address, std::span<uint32_t> into) const {
  auto size = uint64_t{into.size()} * 4;
  for (const auto &mapping : mappings_) {
    if ((address >= mapping.address) && (size <= mapping.size) &&
        (address - mapping.address <= mapping.size - size) && mapping.buffer->cpu()) {
      const auto *from = reinterpret_cast<const volatile uint32_t *>(
          mapping.buffer->cpu() + mapping.offset + (address - mapping.address));
      for (size_t i = 0; i < into.size(); ++i) {
        into[i] = from[i];
      }
      return true;
    }
  }
  return false;
}

void Context::complete(uint32_t timeline, uint32_t sequence) {
  auto *completed = &progress_->completed[timeline];
  if (static_cast<int32_t>(sequence - __atomic_load_n(completed, __ATOMIC_RELAXED)) > 0) {
    __atomic_store_n(completed, sequence, __ATOMIC_RELEASE);
  }
  __atomic_fetch_add(&progress_->generation, 1u, __ATOMIC_RELEASE);
  base::futexWake(reinterpret_cast<int *>(&progress_->generation),
                  std::numeric_limits<size_t>::max());
}

void Context::lose() {
  __atomic_store_n(&progress_->lost, 1u, __ATOMIC_RELEASE);
  __atomic_fetch_add(&progress_->generation, 1u, __ATOMIC_RELEASE);
  base::futexWake(reinterpret_cast<int *>(&progress_->generation),
                  std::numeric_limits<size_t>::max());
}
} // namespace desktop::amdgpu
