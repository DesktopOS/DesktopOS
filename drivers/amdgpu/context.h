/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <base/device.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <gpu/progress.h>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace desktop::amdgpu {

// The process a context's system memory is charged to, shared by the contexts made through one
// connection. Null for the driver's own, whose memory stays the driver's.
using Payer = std::shared_ptr<const base::Process>;

// A hub's process VMIDs, 1 to 15. VMID 0 is the driver's own.
class VmidPool {
public:
  std::optional<uint32_t> take();
  void give(uint32_t vmid);
  // How many take() could still hand out.
  uint32_t available() const;

private:
  uint32_t used_ = 1;
};

// Memory a context allocated, in one of amdgpu's two heaps: VRAM, from the carve-out, or GTT,
// system memory allocated through the GPU's device handle, which the GPU reaches by device address.
// Either arrives zeroed. The driver reaches it through cpu(): the carve-out's write-combining
// mapping, or a write-back mapping of the GTT pages, which the GPU snoops.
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

  // The address of the page at `offset` as the GPU's page tables give it: physical in the
  // carve-out, which the GPU reaches directly, and the device address of a GTT page.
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
  // kGtt: the pages, their device addresses in order, the driver's mapping of them, and the device
  // they were allocated through, which holds them until the buffer is freed.
  base::Pageset pages_;
  base::DeviceRef device_;
  std::vector<uint64_t> frames_;
  base::Vmar mapping_;
};

// One client's GPU address space: its page tables, the VMID it runs in, the buffers it has
// allocated, within its limits, and those of other contexts it has adopted; and its progress page,
// where the driver reports its submissions' completion by timeline. See drivers/gpu.md, The AMD
// native context.
//
// Nothing here waits for the GPU. An unmapped range keeps its entries until the submissions issued
// before it have finished, as amdgpu_vm_update_range syncs a VM's unmapping to its own command
// submissions, because Mesa frees buffers its submissions in flight still read (RADV's preamble
// buffers, for one). Releasing a buffer or destroying the context while the GPU may still use the
// memory is the caller's to prevent.
//
// A submission has finished once it has completed, or once the ring it was on has been restarted
// without completing it, as after a reset: the GPU will not run it, so its memory can go, though
// the progress page never reports it complete.
class Context {
public:
  struct Limits {
    // Frame buffer memory the heap keeps free whatever the context allocates: what is left for the
    // display's clients. Zero for theirs and the driver's own, which may take all there is.
    uint64_t vramReserve = 0;
    // The most system memory the context may hold of its own allocating.
    uint64_t gtt = 0;
  };

  // A context with a VMID from `vmids`, its root table from `heap` and a zeroed progress page,
  // enabled on `hub` over the whole 48-bit range, and with the same VMID and tables on `videoHub`
  // if given, the MMHUB the video engine reaches memory through. Its system memory is charged to
  // `payer`, which holds kCharge, or to the driver if it is null (see pagesetCharge). Null, with
  // `reason` set, if any is exhausted or a hub does not acknowledge its flush.
  static std::unique_ptr<Context> create(MemoryHub &hub, MemoryHub *videoHub, CarveOutHeap &heap,
                                         VmidPool &vmids, const Limits &limits,
                                         base::DeviceRef device, Payer payer, const char *&reason);

  // Unmaps and frees everything, disables the VMID on its hubs and returns it to the pool.
  ~Context();

  Context(const Context &) = delete;
  Context &operator=(const Context &) = delete;

  uint32_t vmid() const { return vmid_; }
  // The application that made the context, as its client named it, or empty for the driver's own.
  const std::string &owner() const { return owner_; }
  void setOwner(std::string owner) { owner_ = std::move(owner); }
  MemoryHub &hub() const { return hub_; }
  // Whether the context's VMID translates through `hub`.
  bool on(const MemoryHub &hub) const { return (&hub == &hub_) || (&hub == videoHub_); }
  // The root directory's physical address.
  uint64_t root() const { return tables_.root(); }
  size_t tablePages() const { return tables_.pagesUsed(); }

  // Changes whenever the page tables do, to a value no context has had before, so a ring can tell
  // whether a VMID's translations have changed since it last flushed them, whichever context held
  // the VMID then.
  uint64_t generation() const { return generation_; }
  // How much of each heap the context holds of its own allocating.
  uint64_t used(Buffer::Heap heap) const {
    return (heap == Buffer::Heap::kVram) ? vramUsed_ : gttUsed_;
  }
  const Limits &limits() const { return limits_; }

  // `size` bytes, rounded up to pages, of `heap`, zeroed. Frame buffer memory starts at a multiple
  // of `alignment`, a power of two of at least a page; system memory is only page-aligned, and is
  // charged to the context's payer. Null if the context may not take that much of the heap (frame
  // buffer memory the heap keeps for others, system memory beyond the context's limit), if the
  // memory is not there, or if the payer has exited.
  Buffer *allocate(Buffer::Heap heap, size_t size, size_t alignment = PageTables::kPageSize);

  // Clears every entry `owner` still has mapping `buffer`, unmapped or not, flushes the VMID if
  // there were any, and lets the buffer go: an allocation leaves the context's count at once, and
  // the memory is freed once nothing else holds it. The GPU must be done with it.
  void release(Buffer *buffer, uint32_t owner = 0);

  // The buffer as something another context can hold, or null if this context does not hold it.
  std::shared_ptr<Buffer> share(const Buffer *buffer) const;

  // Holds another context's buffer, so this context can map it, until release. It counts against
  // the limits of the context that allocated it, not this one's, and its system memory stays
  // charged to that context's payer. A buffer held twice, as a client's two imports of one buffer
  // are, is released twice.
  Buffer *adopt(std::shared_ptr<Buffer> buffer);

  // Maps `size` bytes of `buffer` from `offset` at `address` for `owner`, the client's name for the
  // buffer, all page-aligned, with the page table entry bits `flags`, or the heap's usual ones if
  // zero (PageTables::kReadWrite for frame buffer memory, kSystemReadWrite for system memory).
  // False if they are not aligned, the range lies
  // outside the buffer or overlaps an existing mapping, or the heap has no room for tables. The
  // entries of an unmapped range it overlaps are replaced. Takes effect for the GPU after flush().
  bool map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
           uint64_t flags = 0, uint32_t owner = 0);

  // Why map would refuse those arguments, for reporting a refusal.
  const char *refusal(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size) const;

  // Removes `owner`'s mapping of `buffer` that starts at `address`, as amdgpu_vm_bo_unmap does:
  // another mapping may take its range at once, and its entries are cleared once every submission
  // issued so far has finished (clearUnmapped). False if there is none.
  bool unmap(uint64_t address, const Buffer &buffer, uint32_t owner = 0);

  // Removes every mapping `owner` has of `buffer` as unmap does, returning where they were.
  struct Range {
    uint64_t address;
    uint64_t size;
  };
  std::vector<Range> unmapAll(const Buffer &buffer, uint32_t owner = 0);

  // Clears the entries of unmapped ranges whose submissions have all finished. Takes effect for
  // the GPU at the next flush.
  void clearUnmapped();

  // The page table entry mapping `address`, or zero.
  uint64_t entry(uint64_t address) { return tables_.lookup(address); }

  // Clears `size` bytes of mappings from `address`, as mapped by map, at once. Takes effect after
  // flush().
  void unmap(uint64_t address, uint64_t size);

  // What covers `address`: the mapping, or an unmapped range whose entries are kept, or else the
  // nearest mappings on either side. For reporting a fault.
  std::string describe(uint64_t address) const;

  // Invalidates the VMID's translations on each of its hubs. False if one does not acknowledge.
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

  // Records that `sequence` on `timeline` will never run, since its ring was restarted without
  // completing it. It counts as finished, and the progress page is left alone.
  void abandon(uint32_t timeline, uint32_t sequence);

  // The last sequence on `timeline` that has finished: completed or abandoned.
  uint32_t finished(uint32_t timeline) const { return finished_[timeline]; }

  // Marks the context lost, as <gpu/progress.h> describes, and tells whoever onLost names.
  void lose();

  // Called by lose(), so the client's other ways of learning of it say so too, whichever part of
  // the driver lost the context.
  void onLost(std::function<void()> lost) { whenLost_ = std::move(lost); }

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
    uint32_t owner;
  };

  // An unmapped range whose entries stay until the submissions issued before it have finished.
  struct Unmapped {
    uint64_t address;
    uint64_t size;
    const Buffer *buffer;
    uint32_t owner;
    std::array<uint32_t, DESKTOP_GPU_MAX_TIMELINES> issued;
  };

  // Whether every submission in `issued` has finished.
  bool finished(const std::array<uint32_t, DESKTOP_GPU_MAX_TIMELINES> &issued) const;
  void finish(uint32_t timeline, uint32_t sequence);
  // Moves a mapping to unmapped_, or clears it at once if nothing is in flight. A copy, since it
  // erases the mapping from mappings_.
  void retire(Mapping mapping);
  // Forgets unmapped ranges within `size` bytes from `address`, whose entries a mapping replaces.
  void reuse(uint64_t address, uint64_t size);

  Context(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids, const Limits &limits,
          base::DeviceRef device, Payer payer);

  // A buffer this context holds, and whether it allocated it, so it counts against its limits.
  struct Held {
    std::shared_ptr<Buffer> buffer;
    bool allocated;
  };

  MemoryHub &hub_;
  MemoryHub *videoHub_ = nullptr;
  CarveOutHeap &heap_;
  VmidPool &vmids_;
  Limits limits_;
  // What GTT buffers are allocated through, and who pays for them.
  base::DeviceRef device_;
  Payer payer_;
  uint32_t vmid_ = 0;
  std::string owner_;
  PageTables tables_;
  std::list<Held> buffers_;
  std::vector<Mapping> mappings_;
  std::vector<Unmapped> unmapped_;
  uint64_t vramUsed_ = 0;
  uint64_t gttUsed_ = 0;
  uint64_t generation_ = 0;
  std::array<uint32_t, DESKTOP_GPU_MAX_TIMELINES> issued_{};
  std::array<uint32_t, DESKTOP_GPU_MAX_TIMELINES> finished_{};
  std::function<void()> whenLost_;
  base::Pageset progressPages_;
  base::Vmar progressMapping_;
  desktop_gpu_progress *progress_ = nullptr;
};
} // namespace desktop::amdgpu
