/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU contexts
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/client.h"
#include "../gpuservice/progress.h"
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
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace desktop::amdgpu {

using gpuservice::Payer;

class Context;

// The process VMIDs, 1 to 15, by which the hubs and rings tell address spaces apart, and which
// context holds each. VMID 0 is the driver's own.
//
// A context takes one as it submits work (Context::takeVmid) and holds it until another needs it
// while none of the first's work is in flight, the one unused longest going first, as amdgpu's
// amdgpu_vmid_grab hands them out, so any number of contexts share them. A context made for the
// display's clients or the driver takes one when it is made and keeps it.
class VmidPool {
public:
  // How many VMIDs the contexts that share leave for those that keep theirs: the compositor holds
  // one, and two while the context a reset lost still has buffers on the screen.
  static constexpr uint32_t kKeptForDisplay = 2;

  // A VMID for `context`, which has none: a free one, or one taken from a context that shares and
  // has no work in flight. Nullopt if there is neither, until work finishes.
  std::optional<uint32_t> take(Context &context);
  void give(uint32_t vmid) { holders_[vmid] = {}; }
  // `vmid` is being used now.
  void used(uint32_t vmid) { holders_[vmid].used = ++uses_; }

  // Holds one sharing context at a time to its VMID, as amdgpu reserves one for one address space
  // at a time. False if another is.
  bool reserve(const Context &context);
  void unreserve(const Context &context);

private:
  struct Holder {
    Context *context = nullptr;
    uint64_t used = 0;
  };
  std::array<Holder, 16> holders_{};
  uint64_t uses_ = 0;
  const Context *reserved_ = nullptr;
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

// One client's GPU address space: its page tables, the VMID its work runs in, the buffers it has
// allocated, within its limits, and those of other contexts it has adopted; and, as a Progress, its
// timelines and the progress page where the driver reports its submissions' completion. See
// drivers/gpu.md, The AMD native context.
//
// Nothing here waits for the GPU. An unmapped range keeps its entries until the submissions issued
// before it have finished (Progress::finished), as amdgpu_vm_update_range syncs a VM's unmapping to
// its own command submissions, because Mesa frees buffers its submissions in flight still read
// (RADV's preamble buffers, for one). Releasing a buffer or destroying the context while the GPU
// may still use the memory is the caller's to prevent.
class Context : public gpuservice::Progress {
public:
  struct Limits {
    // Frame buffer memory the heap keeps free whatever the context allocates: what is left for the
    // display's clients. Zero for theirs and the driver's own, which may take all there is.
    uint64_t vramReserve = 0;
    // The most system memory the context may hold of its own allocating.
    uint64_t gtt = 0;
  };

  // Whether a context keeps one VMID from when it is made, or shares the others' (VmidPool).
  enum class Vmid { kKept, kShared };

  // A context with its root table from `heap` and a zeroed progress page, whose VMID comes from
  // `vmids` as `vmid` says, enabled on `hub` over the whole 48-bit range, and with the same VMID
  // and tables on `videoHub` if given, the MMHUB the video engine reaches memory through. Its
  // system memory is charged to `payer`, which holds kCharge, or to the driver if it is null (see
  // pagesetCharge). Null, with `reason` set, if any is exhausted or a hub does not acknowledge its
  // flush.
  static std::unique_ptr<Context> create(MemoryHub &hub, MemoryHub *videoHub, CarveOutHeap &heap,
                                         VmidPool &vmids, Vmid vmid, const Limits &limits,
                                         base::DeviceRef device, Payer payer, const char *&reason);

  // Unmaps and frees everything, and if it holds a VMID, disables it on its hubs and returns it to
  // the pool.
  ~Context();

  Context(const Context &) = delete;
  Context &operator=(const Context &) = delete;

  // The VMID its work runs in, or zero while it has none. Work in flight holds it there.
  uint32_t vmid() const { return vmid_; }
  bool keepsVmid() const { return keepsVmid_; }

  // Makes sure the context has a VMID, for a submission made before anything is waited for. False
  // if every one is taken by work in flight, until some finishes.
  bool takeVmid();

  // Whether none of its work is in flight.
  bool idle() const { return finished(issued()); }

  // Whose work the context's is (gpuservice::Client::owner), or empty for the driver's own.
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
  // Without a VMID there is nothing to do, since taking one has every ring flush it first.
  bool flush();

  // Whether `size` bytes from `address` lie in one mapping, as amdgpu_cs_find_mapping requires of
  // an indirect buffer.
  bool mapped(uint64_t address, uint64_t size) const;

  // Reads dwords at `address` through the driver's view of the buffer mapped there, for reporting
  // what a stuck ring was running. False if they do not lie in one mapping.
  bool read(uint64_t address, std::span<uint32_t> into) const;

private:
  friend class VmidPool;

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
    Sequences issued;
  };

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
  bool keepsVmid_ = false;
  std::string owner_;
  PageTables tables_;
  std::list<Held> buffers_;
  std::vector<Mapping> mappings_;
  std::vector<Unmapped> unmapped_;
  uint64_t vramUsed_ = 0;
  uint64_t gttUsed_ = 0;
  uint64_t generation_ = 0;
};
} // namespace desktop::amdgpu
