/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel address space layout
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/pte.h>
#include <cstring>
#include <elf.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/layout.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <kernel/random.h>
#include <kernel/runtime.h>

// See kernel/include/kernel/layout.h and kernel/layout.md.

// The image's relocations, as the linker script brackets them. The link refuses any but relative
// ones (tools/link-and-split.py), and writes each one's linked value in place, so the image is
// already correct where it was linked and only a slide needs applying.
extern "C" {
extern const uint64_t __relr_start[] Hidden;
extern const uint64_t __relr_end[] Hidden;
extern const Elf64_Rela __rela_start[] Hidden;
extern const Elf64_Rela __rela_end[] Hidden;
}

namespace desktop::kernel {

constinit KernelLayout Layout = {
    .imagePhysical = 0,
    .slide = 0,
    .directMap = kFixedDirectMapBase,
    .directMapOffset = 0,
    .pool = kFixedPoolBase,
    .earlyDevices = kFixedEarlyDeviceBase,
    .selfMapSlot = kFixedSelfMapSlot,
    .sources = 0,
};

uintptr_t kernelLinkAddress(uintptr_t address) {
  auto start = reinterpret_cast<uintptr_t>(&__executable_start);
  auto end = reinterpret_cast<uintptr_t>(&_end);
  return ((address >= start) && (address < end)) ? address - Layout.slide : address;
}

namespace boot {
namespace {

// The level 4 slots regions are placed in: the kernel half, less the last slot. That one holds
// where the image is linked and what else boot reaches before the kernel's own address space
// exists (kLinkMappingBase), so no region placed at random may overlap it.
constexpr unsigned kFirstSlot = 256;
constexpr unsigned kLinkSlot = 511;
constexpr uint64_t kGigabytesPerSlot = 512;

// The canonical address of a gigabyte counted from the bottom of the 256 TB space, so the kernel
// half's gigabytes start at kFirstSlot * kGigabytesPerSlot.
uintptr_t gigabyteAddress(uint64_t gigabyte) {
  auto address = gigabyte * kLargePageSize;
  return (address & (uint64_t{1} << 47)) ? (address | 0xffff000000000000) : address;
}

// Domain separation for the two uses of the key, so the keystream drawn from never equals a key the
// mixing produced.
constexpr uint8_t kMixNonce[12] = {'l', 'a', 'y', 'o', 'u', 't', ' ', 'm', 'i', 'x', 0, 0};
constexpr uint8_t kDrawNonce[12] = {'l', 'a', 'y', 'o', 'u', 't', ' ', 'd', 'r', 'a', 'w', 0};

// Values below a bound, from the entropy's keystream. A 64-bit value reduced modulo a bound below
// 2^18 is uniform to within 2^-46, which no guess can exploit.
class Draws {
public:
  explicit Draws(const LayoutEntropy &entropy) : entropy_(entropy) {}
  ~Draws() { memset(block_, 0, sizeof(block_)); }
  Draws(const Draws &) = delete;
  Draws &operator=(const Draws &) = delete;

  uint64_t below(uint64_t bound) {
    if (used_ == sizeof(block_) / sizeof(uint64_t)) {
      entropy_.block(counter_++, block_);
      used_ = 0;
    }

    uint64_t value;
    memcpy(&value, block_ + sizeof(value) * used_++, sizeof(value));
    return value % bound;
  }

private:
  const LayoutEntropy &entropy_;
  uint8_t block_[64] = {};
  uint32_t counter_ = 0;
  size_t used_ = sizeof(block_) / sizeof(uint64_t);
};

// The slots no region has taken yet.
class Slots {
public:
  void take(unsigned slot) { taken_[slot / 64] |= uint64_t{1} << (slot % 64); }

  // A free slot in [kFirstSlot, kLinkSlot), each equally likely.
  unsigned pick(Draws &draws) {
    unsigned free = 0;
    for (auto slot = kFirstSlot; slot < kLinkSlot; ++slot) {
      free += isFree(slot) ? 1 : 0;
    }

    auto index = draws.below(free);
    for (auto slot = kFirstSlot;; ++slot) {
      if (isFree(slot) && !index--) {
        take(slot);
        return slot;
      }
    }
  }

private:
  bool isFree(unsigned slot) const { return !(taken_[slot / 64] & (uint64_t{1} << (slot % 64))); }

  uint64_t taken_[8] = {};
};

// A gigabyte at random in a slot no other region has.
uintptr_t pickGigabyte(Slots &slots, Draws &draws) {
  auto slot = slots.pick(draws);
  return gigabyteAddress(slot * kGigabytesPerSlot + draws.below(kGigabytesPerSlot));
}

// Adds the slide to the pointer at `address`. Through memcpy, since a relocation need only be at an
// even address: a packed structure, such as the x86-64 TSS, can hold a pointer at an address that
// is a multiple of four or two.
void slide(uintptr_t address, uintptr_t amount) {
  uint64_t value;
  memcpy(&value, reinterpret_cast<const void *>(address), sizeof(value));
  value += amount;
  memcpy(reinterpret_cast<void *>(address), &value, sizeof(value));
}

// Adds the slide to every pointer the image holds to itself. Runs at the image's link address, so
// each relocation's offset is where to write.
void relocate(uintptr_t amount) {
  for (auto *entry = __rela_start; entry != __rela_end; ++entry) {
    auto value = entry->r_addend + amount;
    memcpy(reinterpret_cast<void *>(entry->r_offset), &value, sizeof(value));
  }

  // DT_RELR: an even entry is the address of the next word to relocate; an odd one is a bitmap
  // whose bits after the lowest say which of the 63 words after the last one relocated are.
  uintptr_t where = 0;
  for (auto *entry = __relr_start; entry != __relr_end; ++entry) {
    if (!(*entry & 1)) {
      slide(*entry, amount);
      where = *entry + sizeof(uint64_t);
      continue;
    }

    auto bits = *entry >> 1;
    for (size_t index = 0; bits; ++index, bits >>= 1) {
      if (bits & 1) {
        slide(where + index * sizeof(uint64_t), amount);
      }
    }
    where += 63 * sizeof(uint64_t);
  }
}
} // namespace

void LayoutEntropy::add(const void *data, size_t length, unsigned source) {
  auto bytes = static_cast<const uint8_t *>(data);
  while (length) {
    auto chunk = std::min(length, sizeof(key_));
    for (size_t at = 0; at < chunk; ++at) {
      key_[at] ^= bytes[at];
    }

    uint8_t mixed[64];
    chachaBlock(key_, 0, kMixNonce, mixed);
    memcpy(key_, mixed, sizeof(key_));
    memset(mixed, 0, sizeof(mixed));

    bytes += chunk;
    length -= chunk;
  }

  sources_ |= source;
}

void LayoutEntropy::block(uint32_t counter, uint8_t *out) const {
  chachaBlock(key_, counter, kDrawNonce, out);
}

uintptr_t layoutKernel(const LayoutEntropy &entropy, uint64_t imagePhysical, bool randomize) {
  Layout.imagePhysical = imagePhysical;

  // The image's extent in whole 2 MB pages, both where it was linked and in physical memory. This
  // runs at the link address, so the image's own addresses are its linked ones.
  auto imageStart = reinterpret_cast<uintptr_t>(&__executable_start);
  auto imageEnd = reinterpret_cast<uintptr_t>(&_end);
  auto physicalStart = virtualAddressToPhysical(imageStart) & ~(kMediumPageSize - 1);
  auto physicalEnd =
      (virtualAddressToPhysical(imageEnd) + kMediumPageSize - 1) & ~(kMediumPageSize - 1);
  auto span = physicalEnd - physicalStart;
  auto linkedStart = imageStart & ~(kMediumPageSize - 1);

  if (randomize) {
    Draws draws(entropy);
    Slots slots;

    // The direct map first, since it needs 512 GB, which takes two slots unless it starts on one's
    // boundary. Any gigabyte from which it ends at or below the link slot.
    constexpr uint64_t kFirst = kFirstSlot * kGigabytesPerSlot;
    constexpr uint64_t kLast = (kLinkSlot - 1) * kGigabytesPerSlot;
    auto gigabyte = kFirst + draws.below(kLast - kFirst + 1);
    slots.take(static_cast<unsigned>(gigabyte / kGigabytesPerSlot));
    if (gigabyte % kGigabytesPerSlot) {
      slots.take(static_cast<unsigned>(gigabyte / kGigabytesPerSlot) + 1);
    }
    Layout.directMap = gigabyteAddress(gigabyte);

    if (kHasSelfMap) {
      Layout.selfMapSlot = slots.pick(draws);
    }

    Layout.pool = pickGigabyte(slots, draws);
    Layout.earlyDevices = pickGigabyte(slots, draws);

    // The image anywhere 2 MB aligned within a gigabyte of a slot of its own, so one table of 2 MB
    // pages maps it until the kernel's own address space exists.
    auto pages = span / kMediumPageSize;
    auto gigabyteStart = pickGigabyte(slots, draws);
    auto start = gigabyteStart + draws.below(512 - pages + 1) * kMediumPageSize;
    Layout.slide = start - linkedStart;
    Layout.sources = entropy.sources();
  }

  archMapKernelLayout(linkedStart + Layout.slide, physicalStart, span);
  if (Layout.slide) {
    relocate(Layout.slide);
  }

  return Layout.slide;
}

void reportKernelLayout() {
  if (!Layout.sources) {
    DbgPrintf("Kernel layout fixed: the image at its link address, regions at their usual places");
    return;
  }

  DbgPrintf("Kernel image at %p (slide %lx), direct map at %p, pool at %p, early devices at %p; "
            "drawn from%s%s%s",
            reinterpret_cast<void *>(&__executable_start), Layout.slide,
            reinterpret_cast<void *>(Layout.directMap), reinterpret_cast<void *>(Layout.pool),
            reinterpret_cast<void *>(Layout.earlyDevices),
            (Layout.sources & kLayoutFromFirmware) ? " firmware" : "",
            (Layout.sources & kLayoutFromProcessor) ? " processor" : "",
            (Layout.sources & kLayoutFromCounter) ? " counter" : "");
  if (kHasSelfMap) {
    DbgPrintf("Page table self map in level 4 slot %u", Layout.selfMapSlot);
  }

  if (!(Layout.sources & (kLayoutFromFirmware | kLayoutFromProcessor))) {
    reportPrintf(
        "The kernel's layout came from a counter alone and can be guessed: the firmware gave "
        "no seed and the processor has no random instruction");
  }
}

#ifdef DBG
namespace {
// A word the image holds pointing at itself, which only relocation makes right where the image
// runs.
const void *SelfPointer = &SelfPointer;

void addSlots(uint64_t (&taken)[8], uintptr_t start, uintptr_t end, bool &overlap) {
  auto last = ((end - 1) >> 39) & 0x1ff;
  for (auto slot = (start >> 39) & 0x1ff; slot <= last; ++slot) {
    overlap |=
        (slot < kFirstSlot) || (slot >= kLinkSlot) || ((taken[slot / 64] >> (slot % 64)) & 1);
    taken[slot / 64] |= uint64_t{1} << (slot % 64);
  }
}
} // namespace

void layoutSelfTest() {
  if (*static_cast<const void *const volatile *>(&SelfPointer) != &SelfPointer) {
    panic("A pointer in the kernel's image does not point where the image runs");
  }

  auto start = reinterpret_cast<uintptr_t>(&__executable_start);
  if (kernelLinkAddress(start) != KernelExecutable.phdr(0)->p_vaddr) {
    panic("The kernel's slide does not say where its image runs");
  }

  if (!Layout.sources) {
    if (Layout.slide || (Layout.directMap != kFixedDirectMapBase) ||
        (Layout.pool != kFixedPoolBase) || (Layout.earlyDevices != kFixedEarlyDeviceBase)) {
      panic("The kernel's layout moved with aslr=0");
    }

    DbgPrintf("Kernel layout self test passed (fixed)");
    return;
  }

  if ((Layout.slide % kMediumPageSize) || (Layout.directMap % kLargePageSize) ||
      (Layout.pool % kLargePageSize) || (Layout.earlyDevices % kLargePageSize)) {
    panic("A region of the kernel's layout is misaligned");
  }

  // Every region in level 4 slots of its own, all in the kernel half below the link slot.
  uint64_t taken[8] = {};
  auto overlap = false;
  addSlots(taken, start, reinterpret_cast<uintptr_t>(&_end), overlap);
  addSlots(taken, Layout.directMap, Layout.directMap + 512 * kLargePageSize, overlap);
  addSlots(taken, Layout.pool, Layout.pool + kLargePageSize, overlap);
  addSlots(taken, Layout.earlyDevices, Layout.earlyDevices + kLargePageSize, overlap);
  if (kHasSelfMap) {
    auto self = uintptr_t{Layout.selfMapSlot} << 39;
    addSlots(taken, self, self + 1, overlap);
  }

  if (overlap) {
    panic("Two regions of the kernel's layout share a slot");
  }

  DbgPrintf("Kernel layout self test passed");
}
#endif
} // namespace boot
} // namespace desktop::kernel
