/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU memory and the GGTT
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <base/device.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::intel_gpu {

// System memory the GPU reaches through the GGTT, which the processor maps write-back: the GGTT's
// entries name PAT index 2, which xe gives its own buffers (write-back, coherent both ways), so
// the GPU snoops the processor's caches. The pages need not be contiguous; the GGTT makes them so.
// Destroying one takes it out of the GGTT before its pages go, so nothing the GPU may still use is
// to be destroyed.
class Ggtt;
class Buffer {
public:
  Buffer() = default;
  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;
  ~Buffer();

  uint32_t ggtt() const { return ggtt_; }
  size_t size() const { return size_; }
  uint8_t *bytes() const { return bytes_; }
  template <typename T> T *at(size_t offset) const {
    return reinterpret_cast<T *>(bytes_ + offset);
  }
  uint32_t read32(size_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(bytes_ + offset);
  }
  void write32(size_t offset, uint32_t value) const {
    *reinterpret_cast<volatile uint32_t *>(bytes_ + offset) = value;
  }
  // The pages, which a client maps where the buffer is its own.
  const base::Pageset &pages() const { return pages_; }

  // The device address of the page at `offset`.
  uint64_t deviceAddress(size_t offset) const {
    return addresses_[offset / 0x1000] + (offset & 0xfff);
  }

private:
  friend class Memory;
  Ggtt *owner_ = nullptr;
  // The device the pages were allocated for, which lets them go once the buffer goes, and whether
  // a client's view of them is revoked first.
  base::DeviceRef device_;
  bool revocable_ = false;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *bytes_ = nullptr;
  size_t size_ = 0;
  uint32_t ggtt_ = 0;
  std::vector<uint64_t> addresses_;
};

// The driver's half of the global GTT, the address space the GuC, the display and the engines
// share outside any context's own: entries eight megabytes into BAR 0, one a page. The display's
// surfaces and cursor pictures keep the places intelgpu.cpp gives them below kFirst; buffers come
// from kFirst up, away from the WOPCM's addresses the GuC cannot see through the GGTT (below 8 MB)
// and below GUC_GGTT_TOP, above which the GuC cannot reach.
class Ggtt {
public:
  static constexpr uint32_t kFirst = 48u << 20;
  static constexpr uint32_t kTop = 0xfee00000; // GUC_GGTT_TOP

  explicit Ggtt(const Mmio &mmio) : mmio_(mmio) {}

  // A range of `size` bytes, rounded up to pages, starting at a multiple of `alignment` (a page
  // multiple), or nothing when the space is spent.
  std::optional<uint32_t> reserve(size_t size, uint32_t alignment = 0x1000);
  void release(uint32_t address, size_t size);

  // Points the pages at `address` on `pages`, with the flags of system memory at PAT index 2, or 3
  // (uncached) where `uncached` says so, and makes the update visible: the write buffer emptied and
  // every GT's TLB invalidated.
  void map(uint32_t address, const std::vector<uint64_t> &pages, bool uncached = false);
  // The entry pointing at `page` with those flags, as a display page table holds it too.
  static uint64_t entry(uint64_t page, bool uncached);
  void unmap(uint32_t address, size_t size);

  // What invalidates a GT's GGTT translations, one per GT, run after each update.
  void addInvalidator(std::function<void()> invalidate) {
    invalidators_.push_back(std::move(invalidate));
  }

private:
  void flush();

  const Mmio &mmio_;
  // Free ranges by address, merged as they are released.
  std::map<uint32_t, uint32_t> free_{{kFirst, kTop - kFirst}};
  std::vector<std::function<void()>> invalidators_;
};

// Where a linear surface the display scans out starts in the GGTT: on a 256 KB boundary, as i915
// aligns linear surfaces from display 9 (intel_linear_alignment).
inline constexpr uint32_t kScanoutAlignment = 256u << 10;

// Writes `size` bytes from `start` back from the processor's caches to memory, for what reads them
// without snooping: the GPU's page walks and the display.
void writeBack(const void *start, size_t size);

// The driver's own GPU memory: buffers of system memory the device handle allocates, mapped into
// the GGTT and the driver. Kernel-zeroed when allocated.
class Memory {
public:
  Memory(base::DeviceRef device, Ggtt &ggtt) : device_(device), ggtt_(ggtt) {}

  // Null after logging why, naming the buffer `name`.
  std::unique_ptr<Buffer> allocate(size_t size, const char *name);
  // The same as one run of device addresses, which the GPU reaches uncached where `uncached` says
  // so, as XE_BO_FLAG_NEEDS_UC buffers are.
  std::unique_ptr<Buffer> allocateContiguous(size_t size, const char *name, bool uncached);
  // What the display reads: aligned in the GGTT as a linear surface must be, and uncached there, as
  // xe maps it, so what the driver draws reaches it by writeBack.
  std::unique_ptr<Buffer> allocateScanout(size_t size, const char *name);
  // Pages the GPU reaches only by their device addresses, through a VM's page tables or as page
  // tables themselves, and so not in the GGTT (ggtt() is 0).
  std::unique_ptr<Buffer> allocatePages(size_t size, const char *name);
  // A client's buffer: pages reached through its VMs only, which the driver does not map, which
  // the client maps through a revocable view, and which are charged to `payer` (the pages are the
  // driver's where it is null). Null after logging.
  std::unique_ptr<Buffer> allocateClient(size_t size, const base::Process *payer);

  Ggtt &ggtt() { return ggtt_; }

private:
  // The device's pages, not placed anywhere. Null after logging why.
  std::unique_ptr<Buffer> allocateSystem(size_t size, const char *name);
  // Maps a buffer into the driver and, unless `alignment` is zero, into the GGTT at a multiple of
  // it.
  std::unique_ptr<Buffer> place(std::unique_ptr<Buffer> buffer, const char *name, bool uncached,
                                uint32_t alignment = 0x1000);

  base::DeviceRef device_;
  Ggtt &ggtt_;
};
} // namespace desktop::intel_gpu
