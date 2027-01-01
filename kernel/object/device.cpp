/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <bit>
#include <kernel/device.h>
#include <kernel/iommu.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <memory>

namespace desktop::kernel {
namespace {

// The I/O space is 16 bits on every architecture that has one.
constexpr uint64_t kPortSpace = 0x10000;

// The alignment of a contiguous run of `pages` in a translation: an allocator block's of that size,
// so drivers see the same alignment whether or not their device is translated, and no more than the
// largest block's, so a large run does not use up the addresses below a limit.
size_t runAlignment(size_t pages) {
  size_t alignment = kPageSize;
  while ((alignment < pages * kPageSize) && (alignment < (kPageSize << kMaxAllocationOrder))) {
    alignment *= 2;
  }

  return alignment;
}

// The alignment of the rest of a device's memory in a translation: the largest page a device maps
// that the memory fills, 2 MB or 64 KB, as a GPU's page tables have. Its pages come in blocks as
// large, so the IOMMU can map them with pages of its own as large too.
size_t scatterAlignment(size_t pages) {
  for (auto large : {size_t{2} << 20, size_t{64} << 10}) {
    if (pages * kPageSize >= large) {
      return large;
    }
  }

  return kPageSize;
}

// The order of a device's page, whose memory comes in aligned runs of that size.
unsigned pageOrder(size_t page) {
  return static_cast<unsigned>(std::countr_zero(page / kPageSize));
}
} // namespace

physaddr_t SharedTlbDevice = 0;

Device::Device(const DeviceDescription &description, iommu::Translation *translation)
    : requester_(description.requester),
      sharesTlb_(SharedTlbDevice && (description.requester == kNoRequester) &&
                 (description.registers == SharedTlbDevice)),
      translation_(translation), portCount_(description.portCount) {
  for (uint32_t i = 0; i < portCount_; ++i) {
    ports_[i] = description.ports[i];
  }
}

Device::~Device() {
  // No lock: nothing else can reach a device whose last reference is gone, so nothing can be
  // allocating or unmapping. Whatever the driver left allocated is released with it, since nothing
  // can use the device's memory without the device.
  while (!memory_.empty()) {
    auto &pageset = memory_.front();
    memory_.pop_front();
    pageset.device_ = nullptr;
    release(pageset);
  }
  borrowed_.clear_and_dispose([this](Borrowed *borrowed) {
    release(*borrowed);
    delete borrowed;
  });
}

void Device::release(const Borrowed &borrowed) {
  if (translation_) {
    translation_->unmap(borrowed.address, borrowed.pageset->getSize() / kPageSize);
  }
}

void Device::release(Pageset &pageset) {
  if (translation_) {
    translation_->unmap(pageset.deviceAddress_, pageset.getSize() / kPageSize);
  }

  // It may be the last reference, and destroying a pageset frees its pages, which is safe now that
  // no entry reaches them.
  intrusive_ptr_release(&pageset);
}

void Device::fillInfo(ObjectInfo &info) {
  info.device.requester = requester_;
  info.device.flags = translation_ ? kDeviceTranslated : 0;
  info.device.faults = translation_ ? translation_->faults() : 0;
}

DeviceRef Device::create(const DeviceDescription &description) {
  if (description.portCount > kMaxDevicePorts) {
    throw InvalidParameterException();
  }

  for (uint32_t i = 0; i < description.portCount; ++i) {
    const auto &run = description.ports[i];
    if (!run.count || (uint64_t{run.base} + run.count > kPortSpace)) {
      throw InvalidParameterException();
    }
  }

  // The translation is made the first time a Device names its requester or registers, and then
  // shared.
  auto translation = (description.requester != kNoRequester)
                         ? iommu::translation(description.requester)
                         : iommu::translationAt(description.registers);
  return (new Device(description, translation))->makeShared<Device>();
}

bool Device::decodes(uint32_t base, uint32_t count) const {
  for (uint32_t i = 0; i < portCount_; ++i) {
    const auto &run = ports_[i];
    if ((base >= run.base) && (uint64_t{base} + count <= uint64_t{run.base} + run.count)) {
      return true;
    }
  }

  return false;
}

PagesetRef Device::allocate(size_t size, physaddr_t limit, bool contiguous,
                            std::vector<uint64_t> &addresses) {
  PagesetRef created;
  addresses.clear();

  // The pages asked for, which may be fewer than the device's larger ones hold.
  auto asked = size / kPageSize + ((size % kPageSize) ? 1 : 0);

  if (translation_) {
    // The device sees one run of addresses whatever the pages are, so they can come from anywhere,
    // in runs its IOMMU can map, and the limit applies to the addresses.
    std::vector<physaddr_t> frames;
    created =
        Pageset::createScatter(size, kNoAddressLimit, frames, pageOrder(translation_->pageSize()));
    auto alignment = contiguous ? runAlignment(frames.size()) : scatterAlignment(frames.size());
    auto address = translation_->map(frames.data(), frames.size(), limit, alignment);
    created->deviceAddress_ = address;

    if (contiguous) {
      addresses.push_back(address);
    } else {
      addresses.reserve(asked);
      for (size_t i = 0; i < asked; ++i) {
        addresses.push_back(address + i * kPageSize);
      }
    }
  } else if (contiguous) {
    created = Pageset::createContiguous(size, limit);
    addresses.push_back(created->address());
  } else {
    std::vector<physaddr_t> frames;
    created = Pageset::createScatter(size, limit, frames,
                                     pageOrder(sharesTlb_ ? kSharedTlbPage : kPageSize));
    addresses.assign(frames.begin(), frames.begin() + static_cast<ptrdiff_t>(asked));
  }

  // The list's reference, dropped by unmap() or the destructor.
  intrusive_ptr_add_ref(created.get());

  Spinlock::Region lock(memoryLock_);
  created->device_ = this;
  memory_.push_back(*created);
  return created;
}

void Device::map(Pageset &pageset, physaddr_t limit, std::vector<uint64_t> &addresses) {
  auto pages = pageset.getSize() / kPageSize;
  addresses.clear();
  if (!pageset.deviceFrames(addresses)) {
    throw InvalidParameterException();
  }

  auto borrowed = std::make_unique<Borrowed>();
  borrowed->pageset = &pageset;
  if (translation_) {
    // The unit maps its own pages, so each has to be one aligned run of frames.
    auto whole = translation_->pageSize() / kPageSize;
    if (pages % whole) {
      throw InvalidParameterException();
    }
    for (size_t i = 0; i < pages; ++i) {
      auto first = addresses[i - i % whole];
      if ((first % translation_->pageSize()) || (addresses[i] != first + i % whole * kPageSize)) {
        throw InvalidParameterException();
      }
    }
    borrowed->address =
        translation_->map(addresses.data(), pages, kNoAddressLimit, scatterAlignment(pages));
    for (size_t i = 0; i < pages; ++i) {
      addresses[i] = borrowed->address + i * kPageSize;
    }
  } else if (std::ranges::any_of(addresses, [&](auto frame) {
               return (frame >= limit) || (limit - frame < kPageSize);
             })) {
    throw OutOfBoundsException();
  }

  auto held = false;
  {
    Spinlock::Region lock(memoryLock_);
    held = (pageset.device_ == this) || std::ranges::any_of(borrowed_, [&](const auto &other) {
             return other.pageset == &pageset;
           });
    if (!held) {
      borrowed_.push_back(*borrowed.release());
    }
  }
  if (held) {
    release(*borrowed);
    throw AlreadyExistsException();
  }
}

bool Device::unmap(Pageset &pageset) {
  std::unique_ptr<Borrowed> borrowed;
  {
    Spinlock::Region lock(memoryLock_);
    if (pageset.device_ == this) {
      memory_.erase(memory_.iterator_to(pageset));
      pageset.device_ = nullptr;
    } else {
      auto found = std::ranges::find_if(
          borrowed_, [&](const auto &other) { return other.pageset == &pageset; });
      if (found == borrowed_.end()) {
        return false;
      }
      borrowed.reset(&*found);
      borrowed_.erase(found);
    }
  }

  // Outside the lock, since the unit's confirmation is waited for, and destroying the pageset frees
  // its pages.
  if (borrowed) {
    release(*borrowed);
  } else {
    release(pageset);
  }
  return true;
}
} // namespace desktop::kernel
