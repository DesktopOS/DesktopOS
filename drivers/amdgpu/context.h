/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU contexts
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "heap.h"
#include "hub.h"
#include "vm.h"

#include <array>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <gpu/progress.h>
#include <list>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::amdgpu {

// A hub's process VMIDs, 1 to 15. VMID 0 is the driver's own.
class VmidPool {
public:
  std::optional<uint32_t> take();
  void give(uint32_t vmid);

private:
  uint32_t used_ = 1;
};

// Memory a context allocated, in one of amdgpu's two heaps: VRAM, from the carve-out, or GTT,
// system memory the GPU reaches by physical address. Either arrives zeroed. The driver reaches it
// through cpu(): the carve-out's write-combining mapping, or a write-back mapping of the GTT pages,
// which the GPU snoops.
//
// Other contexts may hold it too (Context::adopt), so it is freed when the last holder releases it:
// VRAM goes back to the heap, and GTT pages are revoked, which ends every client's view of them.
class Buffer {
public:
  enum class Heap { kVram, kGtt };

  Buffer() = default;
  ~Buffer();
  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;

  Heap heap() const { return heap_; }
  size_t size() const { return size_; }
  volatile uint8_t *cpu() const { return cpu_; }

  // kGtt: the pages, which the driver may share with a client.
  const base::Pageset &pages() const { return pages_; }

  // kVram: where the buffer starts in the GPU's frame buffer aperture, which the display engine
  // reads too.
  uint64_t gpu() const { return vram_.gpu; }

  // The physical address of the page at `offset`.
  uint64_t physical(uint64_t offset) const {
    return (heap_ == Heap::kVram) ? vram_.physical + offset
                                  : frames_[offset / 4096] + offset % 4096;
  }

private:
  friend class Context;

  Heap heap_ = Heap::kVram;
  size_t size_ = 0;
  volatile uint8_t *cpu_ = nullptr;
  // kVram: the heap's range, which goes back to `heap_` when the buffer is freed.
  CarveOutHeap *vramHeap_ = nullptr;
  CarveOutRange vram_;
  // kGtt: the pages, their physical addresses in order, and the driver's mapping of them.
  base::Pageset pages_;
  std::vector<uint64_t> frames_;
  base::Vmar mapping_;
};

// One client's GPU address space: its page tables, the VMID it runs in, the buffers it has
// allocated, each heap within a quota, and those of other contexts it has adopted; and its
// progress page, where the driver reports its submissions' completion by timeline. See
// drivers/gpu.md, The AMD native context.
//
// Nothing here waits for the GPU. Unmapping, releasing a buffer or destroying the context while
// the GPU may still use the memory is the caller's to prevent.
class Context {
public:
  struct Limits {
    uint64_t vram = 0;
    uint64_t gtt = 0;
  };

  // A context with a VMID from `vmids`, its root table from `heap` and a zeroed progress page,
  // enabled on `hub` over the whole 48-bit range. Null, with `reason` set, if any is exhausted or
  // the hub does not acknowledge its flush.
  static std::unique_ptr<Context> create(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids,
                                         const Limits &limits, const char *&reason);

  // Unmaps and frees everything, disables the VMID on the hub and returns it to the pool.
  ~Context();

  Context(const Context &) = delete;
  Context &operator=(const Context &) = delete;

  uint32_t vmid() const { return vmid_; }
  MemoryHub &hub() const { return hub_; }
  // The root directory's physical address.
  uint64_t root() const { return tables_.root(); }
  size_t tablePages() const { return tables_.pagesUsed(); }

  // Changes whenever the page tables do, to a value no context has had before, so a ring can tell
  // whether a VMID's translations have changed since it last flushed them, whichever context held
  // the VMID then.
  uint64_t generation() const { return generation_; }
  uint64_t used(Buffer::Heap heap) const {
    return (heap == Buffer::Heap::kVram) ? vramUsed_ : gttUsed_;
  }

  // `size` bytes, rounded up to pages, of `heap`, zeroed. Frame buffer memory starts at a multiple
  // of `alignment`, a power of two of at least a page; system memory is only page-aligned. Null if
  // the context's quota for the heap would be exceeded or the memory is not there.
  Buffer *allocate(Buffer::Heap heap, size_t size, size_t alignment = PageTables::kPageSize);

  // Unmaps every mapping of `buffer`, flushes the VMID if there were any, and lets it go: an
  // allocation leaves the quota at once, and the memory is freed once no other context holds it.
  void release(Buffer *buffer);

  // The buffer as something another context can hold, or null if this context does not hold it.
  std::shared_ptr<Buffer> share(const Buffer *buffer) const;

  // Holds another context's buffer, so this context can map it, until release. It counts against
  // the quota of the context that allocated it, not this one's.
  Buffer *adopt(std::shared_ptr<Buffer> buffer);

  // Maps `size` bytes of `buffer` from `offset` at `address`, all page-aligned, with the page table
  // entry bits `flags`, or the heap's usual ones if zero (PageTables::kReadWrite for frame buffer
  // memory, kSystemReadWrite for system memory). False if they are not aligned, the range lies
  // outside the buffer or overlaps an existing mapping, or the heap has no room for tables. Takes
  // effect for the GPU after flush().
  bool map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
           uint64_t flags = 0);

  // Removes the mapping of `buffer` that starts at `address`, as amdgpu_vm_bo_unmap does. False if
  // there is none. Takes effect after flush().
  bool unmap(uint64_t address, const Buffer &buffer);

  // Removes every mapping of `buffer`, returning how many there were. Takes effect after flush().
  size_t unmapAll(const Buffer &buffer);

  // The page table entry mapping `address`, or zero.
  uint64_t entry(uint64_t address) { return tables_.lookup(address); }

  // Clears `size` bytes of mappings from `address`, as mapped by map. Takes effect after flush().
  void unmap(uint64_t address, uint64_t size);

  // Invalidates the VMID's translations. False if the hub does not acknowledge.
  bool flush();

  // Whether `size` bytes from `address` lie in one mapping, as amdgpu_cs_find_mapping requires of
  // an indirect buffer.
  bool mapped(uint64_t address, uint64_t size) const;

  // Reads dwords at `address` through the driver's view of the buffer mapped there, for reporting
  // what a stuck ring was running. False if they do not lie in one mapping.
  bool read(uint64_t address, std::span<uint32_t> into) const;

  // The next sequence on `timeline`, below DESKTOP_GPU_MAX_TIMELINES. Sequences start at 1.
  uint32_t nextSequence(uint32_t timeline) { return ++issued_[timeline]; }

  // The last sequence issued on `timeline`, or zero.
  uint32_t issued(uint32_t timeline) const { return issued_[timeline]; }

  // Records that `sequence` has completed on `timeline` and wakes waiters, as <gpu/progress.h>
  // describes. An earlier sequence than the page holds is ignored.
  void complete(uint32_t timeline, uint32_t sequence);

  // Marks the context lost, as <gpu/progress.h> describes.
  void lose();

  // The progress page as the driver reads it, and its pages, which the client maps read-only.
  const desktop_gpu_progress &progress() const { return *progress_; }
  const base::Pageset &progressPages() const { return progressPages_; }

private:
  void changed();

  struct Mapping {
    uint64_t address;
    uint64_t size;
    const Buffer *buffer;
    uint64_t offset;
  };

  Context(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids, const Limits &limits);

  // A buffer this context holds, and whether it allocated it, so it counts against the quota.
  struct Held {
    std::shared_ptr<Buffer> buffer;
    bool allocated;
  };

  MemoryHub &hub_;
  CarveOutHeap &heap_;
  VmidPool &vmids_;
  Limits limits_;
  uint32_t vmid_ = 0;
  PageTables tables_;
  std::list<Held> buffers_;
  std::vector<Mapping> mappings_;
  uint64_t vramUsed_ = 0;
  uint64_t gttUsed_ = 0;
  uint64_t generation_ = 0;
  std::array<uint32_t, DESKTOP_GPU_MAX_TIMELINES> issued_{};
  base::Pageset progressPages_;
  base::Vmar progressMapping_;
  desktop_gpu_progress *progress_ = nullptr;
};
} // namespace desktop::amdgpu
