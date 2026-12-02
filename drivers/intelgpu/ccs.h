/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Clearing compression's metadata
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt_setup.h"
#include "guc.h"
#include "memory.h"
#include "submission.h"
#include "vm.h"

#include <base/async.h>
#include <base/executor.h>
#include <memory>
#include <vector>

namespace desktop::intel_gpu {

// Flat CCS: compression's metadata, a byte for each 512 bytes of memory, kept in memory firmware
// sets aside and found from the memory's physical address, so it outlives a page's owner. Memory
// the GPU reads or writes through a compressed PAT index must have its metadata cleared first, or
// what a page's last owner left there would make the GPU or the display decompress its contents
// into something else; cleared, every block reads as it is stored. The driver clears a buffer's on
// the copy engine before its first compressed use, as xe clears a buffer's when it creates one
// (xe_migrate_clear with XE_MIGRATE_CLEAR_FLAG_CCS_DATA). See README.md#compression.
class FlatCcs {
public:
  // A VM of the driver's with scratch pages, with address space ID `asid` and invalidated by
  // `gucs`, and a queue on the copy engine `engine` in it, made through `submission`. Null after
  // logging.
  static std::unique_ptr<FlatCcs> create(base::Executor &executor, Memory &memory,
                                         Submission &submission, std::vector<Guc *> gucs,
                                         uint32_t asid, const gt::Engine &engine);

  // Clears the metadata of every page of `buffer`, unless `cleared` says it already has been, and
  // then sets `cleared`; one buffer at a time, each once the copy engine has finished. Whatever the
  // buffer holds then reads as it is stored, through any PAT index. False after logging, and for
  // every buffer once a clear has not finished.
  base::Async<bool> clear(const Buffer &buffer, bool &cleared);

private:
  FlatCcs(base::Executor &executor, Memory &memory) : memory_(memory), lock_(executor) {}

  Memory &memory_;
  std::unique_ptr<Vm> vm_;
  std::unique_ptr<Queue> queue_;
  base::AsyncMutex lock_;
  bool broken_ = false;
};
} // namespace desktop::intel_gpu
