/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A GPU address space with its own page tables
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "guc.h"
#include "memory.h"
#include "ppgtt.h"

#include <base/async.h>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace desktop::intel_gpu {

class Queue;

// A VM, as xe_vm makes one: page tables of its own in system memory, an address space ID (ASID)
// the engines tag its translations with, and the contexts that run in it. Its mappings name
// pages by their device addresses, so they need no GGTT space. Both GTs' engines may run its
// contexts, so both GuCs invalidate its translations.
class Vm {
public:
  // A VM with `asid`, with scratch pages where `scratch` (DRM_XE_VM_CREATE_FLAG_SCRATCH_PAGE),
  // whose translations `gucs` invalidate. Null after logging.
  static std::unique_ptr<Vm> create(Memory &memory, std::vector<Guc *> gucs, uint32_t asid,
                                    bool scratch);
  // The VM's contexts must be gone first, and nothing may run in it.
  ~Vm();

  uint32_t asid() const { return asid_; }
  uint64_t rootEntry() const { return tree_.descriptor(); }
  bool scratch() const { return tree_.scratch(); }
  // Counts mappings that may replace translations an engine holds (xe's tlb_flush_seqno): a
  // context whose last job saw another count invalidates its translations first. A VM with scratch
  // pages invalidates before every job instead (batch_invalidate_tlb), since a translation of
  // scratch may be cached where a mapping now is.
  uint32_t flushes() const { return flushes_; }

  // Maps `size` bytes of `buffer` from `offset` at `address`, all page multiples, with PAT index
  // `pat`, read-only where `readOnly`, in the largest pages the buffer's memory allows
  // (ppgtt::Tree::map). Any index the hardware has will do: what clients may map with is checked
  // where they bind (ppgtt::patProblem). False after logging, as for a reserved index.
  bool map(uint64_t address, const Buffer &buffer, size_t offset, size_t size, unsigned pat,
           bool readOnly);
  // Maps `size` bytes from `address` to nothing: reads give zeros and writes are dropped
  // (DRM_XE_VM_BIND_FLAG_NULL). False after logging.
  bool mapNull(uint64_t address, uint64_t size);
  // Waits for the jobs the VM's contexts had queued, then empties the range and has each GT
  // invalidate its translations of it, and of any larger page or 64 KiB run the range covers part
  // of, as xe's unbind waits on the VM's work before its page table update and invalidation. Page
  // tables left empty are freed after that. Once this answers true, memory mapped only there may be
  // freed. False after logging, leaving the mapping where the jobs did not finish.
  base::Async<bool> unmap(uint64_t address, uint64_t size);

private:
  friend class Queue;
  class TablePages : public ppgtt::Pages {
  public:
    explicit TablePages(Memory &memory) : memory_(memory) {}
    std::optional<ppgtt::Page> allocate() override;
    void free(const ppgtt::Page &page) override;
    void flush(const ppgtt::Page &page) override;

  private:
    Memory &memory_;
    std::map<uint64_t, std::unique_ptr<Buffer>> buffers_;
  };

  Vm(Memory &memory, std::vector<Guc *> gucs, uint32_t asid, bool scratch);

  std::vector<Guc *> gucs_;
  uint32_t asid_;
  std::unique_ptr<TablePages> pages_;
  ppgtt::Tree tree_;
  uint32_t flushes_ = 0;
  std::vector<Queue *> queues_;
};
} // namespace desktop::intel_gpu
