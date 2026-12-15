/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU contexts
 *   Desktop Drivers
 **********************************************************/
#include "context.h"

#include <algorithm>
#include <base/process.h>
#include <cstdio>
#include <cstring>
#include <exception>

namespace desktop::amdgpu {
namespace {

uint64_t alignUp(uint64_t value, uint64_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

// Every context's table generations come from here, so none repeats.
uint64_t lastGeneration = 0;
} // namespace

std::optional<uint32_t> VmidPool::take(Context &context) {
  uint32_t chosen = 0;
  uint32_t available = 0;
  for (uint32_t vmid = 1; vmid < holders_.size(); ++vmid) {
    if (!holders_[vmid].context) {
      chosen = chosen ? chosen : vmid;
      ++available;
    }
  }
  if (available <= (context.keepsVmid() ? 0 : kKeptForDisplay)) {
    chosen = 0;
    for (uint32_t vmid = 1; vmid < holders_.size(); ++vmid) {
      const auto &[holder, used] = holders_[vmid];
      if (holder && !holder->keepsVmid() && (holder != reserved_) && holder->idle() &&
          (!chosen || (used < holders_[chosen].used))) {
        chosen = vmid;
      }
    }
    if (!chosen) {
      return std::nullopt;
    }
    holders_[chosen].context->vmid_ = 0;
  }
  holders_[chosen] = {&context, ++uses_};
  return chosen;
}

bool VmidPool::reserve(const Context &context) {
  if (reserved_ && (reserved_ != &context)) {
    return false;
  }
  reserved_ = &context;
  return true;
}

void VmidPool::unreserve(const Context &context) {
  if (reserved_ == &context) {
    reserved_ = nullptr;
  }
}

Context::Context(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids, const Limits &limits,
                 base::DeviceRef device, Payer payer)
    : hub_(hub), heap_(heap), vmids_(vmids), limits_(limits), device_(device),
      payer_(std::move(payer)), tables_(heap) {
  changed();
}

void Context::changed() { generation_ = ++lastGeneration; }

std::unique_ptr<Context> Context::create(MemoryHub &hub, MemoryHub *videoHub, CarveOutHeap &heap,
                                         VmidPool &vmids, Vmid vmid, const Limits &limits,
                                         base::DeviceRef device, Payer payer, const char *&reason) {
  std::unique_ptr<Context> context(new Context(hub, heap, vmids, limits, device, std::move(payer)));
  context->videoHub_ = videoHub;
  if (!context->tables_.valid()) {
    reason = "the frame buffer heap has no page for its root table";
    return nullptr;
  }
  if (!context->allocatePage(reason)) {
    return nullptr;
  }

  context->keepsVmid_ = vmid == Vmid::kKept;
  if (!context->keepsVmid_) {
    return context;
  }
  if (!context->takeVmid()) {
    reason = "every VMID is in use";
    return nullptr;
  }
  if (!context->flush()) {
    reason = "a hub did not acknowledge the VMID's flush";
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

  // The pages are every client's view too. They are revoked once the driver's own mapping has gone,
  // and freed once the device lets them go too; the GPU is done with them by now.
  try {
    base::Pageset revoking;
    if (pages_.valid()) {
      revoking = pages_.duplicate(PagesetRights::kRevoke);
    }
    mapping_ = {};
    pages_ = {};
    if (revoking.valid()) {
      revoking.revoke();
      device_.unmap(revoking);
    }
  } catch (const std::exception &) {
  }
}

bool Context::takeVmid() {
  if (vmid_) {
    vmids_.used(vmid_);
    return true;
  }
  auto vmid = vmids_.take(*this);
  if (!vmid) {
    return false;
  }
  vmid_ = *vmid;
  hub_.enableContext(vmid_, tables_.root());
  if (videoHub_) {
    videoHub_->enableContext(vmid_, tables_.root());
  }
  // Any ring may have run another context's work in the VMID since it last ran this one's.
  changed();
  return true;
}

Context::~Context() {
  vmids_.unreserve(*this);
  if (vmid_) {
    hub_.disableContext(vmid_);
    (void)hub_.flush(vmid_);
    if (videoHub_) {
      videoHub_->disableContext(vmid_);
      (void)videoHub_->flush(vmid_);
    }
    vmids_.give(vmid_);
  }
}

Buffer *Context::allocate(Buffer::Heap heap, size_t size, size_t alignment) {
  if (!size) {
    return nullptr;
  }
  size = alignUp(size, PageTables::kPageSize);
  if (heap == Buffer::Heap::kVram) {
    auto available = heap_.available();
    if ((available < limits_.vramReserve) || (size > available - limits_.vramReserve)) {
      return nullptr;
    }
  } else if ((size > limits_.gtt) || (gttUsed_ > limits_.gtt - size)) {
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
    // Device memory stays at the same addresses for its lifetime, and comes zeroed.
    try {
      buffer->frames_.resize(size / PageTables::kPageSize);
      buffer->pages_ = device_.allocate(size, 0, buffer->frames_.data(), kPagesetRevocable);
      buffer->device_ = device_;
      buffer->mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
      buffer->cpu_ = reinterpret_cast<volatile uint8_t *>(
          buffer->mapping_.map(buffer->pages_, size, MemoryPermissions::kReadWrite,
                               MemoryCache::kWriteBack, 0, buffer->mapping_.start()));
      gpuservice::charge(buffer->pages_, payer_);
    } catch (const std::exception &) {
      return nullptr;
    }
  }

  (heap == Buffer::Heap::kVram ? vramUsed_ : gttUsed_) += size;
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

void Context::retire(Mapping mapping) {
  std::erase_if(mappings_, [&](const Mapping &other) {
    return (other.address == mapping.address) && (other.buffer == mapping.buffer) &&
           (other.owner == mapping.owner);
  });
  if (finished(issued())) {
    tables_.unmap(mapping.address, mapping.size);
    changed();
    return;
  }
  unmapped_.push_back({mapping.address, mapping.size, mapping.buffer, mapping.owner, issued()});
}

void Context::reuse(uint64_t address, uint64_t size) {
  auto end = address + size;
  std::vector<Unmapped> kept;
  for (const auto &range : unmapped_) {
    auto rangeEnd = range.address + range.size;
    if ((rangeEnd <= address) || (end <= range.address)) {
      kept.push_back(range);
      continue;
    }
    if (range.address < address) {
      kept.push_back(
          {range.address, address - range.address, range.buffer, range.owner, range.issued});
    }
    if (end < rangeEnd) {
      kept.push_back({end, rangeEnd - end, range.buffer, range.owner, range.issued});
    }
  }
  unmapped_ = std::move(kept);
}

std::vector<Context::Range> Context::unmapAll(const Buffer &buffer, uint32_t owner) {
  std::vector<Mapping> gone;
  for (const auto &mapping : mappings_) {
    if ((mapping.buffer == &buffer) && (mapping.owner == owner)) {
      gone.push_back(mapping);
    }
  }
  std::vector<Range> ranges;
  for (const auto &mapping : gone) {
    retire(mapping);
    ranges.push_back({mapping.address, mapping.size});
  }
  return ranges;
}

bool Context::unmap(uint64_t address, const Buffer &buffer, uint32_t owner) {
  auto found = std::find_if(mappings_.begin(), mappings_.end(), [&](const Mapping &mapping) {
    return (mapping.address == address) && (mapping.buffer == &buffer) && (mapping.owner == owner);
  });
  if (found == mappings_.end()) {
    return false;
  }
  retire(*found);
  return true;
}

void Context::clearUnmapped() {
  auto cleared = std::erase_if(unmapped_, [this](const Unmapped &range) {
    if (!finished(range.issued)) {
      return false;
    }
    tables_.unmap(range.address, range.size);
    return true;
  });
  if (cleared) {
    changed();
  }
}

void Context::release(Buffer *buffer, uint32_t owner) {
  // The GPU must not reach the memory through a stale translation once it is reused, so whatever
  // still maps it goes now.
  bool cleared = false;
  std::erase_if(mappings_, [&](const Mapping &mapping) {
    if ((mapping.buffer != buffer) || (mapping.owner != owner)) {
      return false;
    }
    tables_.unmap(mapping.address, mapping.size);
    cleared = true;
    return true;
  });
  std::erase_if(unmapped_, [&](const Unmapped &range) {
    if ((range.buffer != buffer) || (range.owner != owner)) {
      return false;
    }
    tables_.unmap(range.address, range.size);
    cleared = true;
    return true;
  });
  if (cleared) {
    changed();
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

const char *Context::refusal(uint64_t address, const Buffer &buffer, uint64_t offset,
                             uint64_t size) const {
  constexpr auto kPage = PageTables::kPageSize;
  if ((address % kPage) || (offset % kPage) || (size % kPage) || !size || (offset > buffer.size_) ||
      (size > buffer.size_ - offset)) {
    return "the range is unaligned or outside the buffer";
  }
  auto overlaps = std::any_of(mappings_.begin(), mappings_.end(), [&](const Mapping &mapping) {
    return (address < mapping.address + mapping.size) && (mapping.address < address + size);
  });
  return overlaps ? "it overlaps another mapping" : "the frame buffer heap has no page for a table";
}

bool Context::map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
                  uint64_t flags, uint32_t owner) {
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

  // The new entries replace an unmapped range's, which submissions in flight may still read. They
  // would read the new buffer, as they would once amdgpu had cleared the range and mapped again.
  reuse(address, size);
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
    mappings_.push_back({address, size, &buffer, offset, owner});
  } else {
    // Some entries may have been written, and an unmapped range's that are left would outlive the
    // record that clears them.
    tables_.unmap(address, size);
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
  reuse(address, size);
}

bool Context::flush() {
  if (!vmid_) {
    return true;
  }
  auto acknowledged = hub_.flush(vmid_);
  return (!videoHub_ || videoHub_->flush(vmid_)) && acknowledged;
}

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

std::string Context::describe(uint64_t address) const {
  auto range = [](const char *what, uint64_t start, uint64_t size, const Buffer *buffer) {
    char text[160];
    snprintf(text, sizeof(text), "%s %llx-%llx (%s buffer of %zu bytes at physical %llx)", what,
             static_cast<unsigned long long>(start), static_cast<unsigned long long>(start + size),
             (buffer->heap() == Buffer::Heap::kVram) ? "VRAM" : "GTT", buffer->size(),
             static_cast<unsigned long long>(buffer->physical(0)));
    return std::string(text);
  };
  for (const auto &mapping : mappings_) {
    if ((address >= mapping.address) && (address - mapping.address < mapping.size)) {
      return range("mapped by", mapping.address, mapping.size, mapping.buffer);
    }
  }
  for (const auto &unmapped : unmapped_) {
    if ((address >= unmapped.address) && (address - unmapped.address < unmapped.size)) {
      return range("in the unmapped range", unmapped.address, unmapped.size, unmapped.buffer);
    }
  }

  const Mapping *below = nullptr;
  const Mapping *above = nullptr;
  for (const auto &mapping : mappings_) {
    if ((mapping.address < address) && (!below || (mapping.address > below->address))) {
      below = &mapping;
    }
    if ((mapping.address > address) && (!above || (mapping.address < above->address))) {
      above = &mapping;
    }
  }
  std::string text = "unmapped, between ";
  text += below ? range("the mapping", below->address, below->size, below->buffer) : "nothing";
  text += " and ";
  text += above ? range("the mapping", above->address, above->size, above->buffer) : "nothing";
  char counts[64];
  snprintf(counts, sizeof(counts), "; %zu mappings, %zu unmapped ranges kept", mappings_.size(),
           unmapped_.size());
  return text + counts;
}
} // namespace desktop::amdgpu
