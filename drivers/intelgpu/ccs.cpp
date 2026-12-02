/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Clearing compression's metadata
 *   Desktop Drivers
 **********************************************************/
#include "ccs.h"

#include "gt_registers.h"
#include "lrc.h"

#include <base/log.h>
#include <chrono>
#include <cstring>

using namespace std::chrono_literals;

namespace desktop::intel_gpu {
namespace {
// Where the batch is mapped, where the buffer being cleared is, and an address never mapped, whose
// scratch pages read as zeros: the metadata the copy engine reads for the buffer's.
constexpr uint64_t kBatch = uint64_t{1} << 32;
constexpr uint64_t kTarget = uint64_t{1} << 40;
constexpr uint64_t kZeros = uint64_t{1} << 46;
// The batch is read cached and coherent, as the driver's other batches are.
constexpr unsigned kBatchPat = 1;
// A copy of a few megabytes of metadata takes well under this.
constexpr auto kClearLimit = 1000ms;
} // namespace

std::unique_ptr<FlatCcs> FlatCcs::create(base::Executor &executor, Memory &memory,
                                         Submission &submission, std::vector<Guc *> gucs,
                                         uint32_t asid, const gt::Engine &engine) {
  auto ccs = std::unique_ptr<FlatCcs>(new FlatCcs(executor, memory));
  ccs->vm_ = Vm::create(memory, std::move(gucs), asid, true);
  if (!ccs->vm_) {
    return nullptr;
  }
  ccs->queue_ = submission.createQueue(engine, ccs->vm_.get());
  if (!ccs->queue_) {
    return nullptr;
  }
  return ccs;
}

base::Async<bool> FlatCcs::clear(const Buffer &buffer, bool &cleared) {
  auto held = co_await lock_.lock();
  if (cleared) {
    co_return true;
  }
  if (broken_) {
    co_return false;
  }
  auto dwords =
      lrc::clearCcsBatch(kTarget, buffer.size() / ppgtt::kPage, kZeros, gt::kMocsUncached);
  auto batch = memory_.allocatePages(dwords.size() * sizeof(uint32_t), "flat CCS batch");
  if (!batch) {
    co_return false;
  }
  std::memset(batch->bytes(), 0, batch->size());
  std::memcpy(batch->bytes(), dwords.data(), dwords.size() * sizeof(uint32_t));
  if (!vm_->map(kBatch, *batch, 0, batch->size(), kBatchPat, true)) {
    co_return false;
  }
  // Compressed, as xe_migrate_clear maps what it clears only the metadata of.
  if (!vm_->map(kTarget, buffer, 0, buffer.size(), gt::kPatCompressedUncached, false)) {
    (void)co_await vm_->unmap(kBatch, batch->size());
    co_return false;
  }
  auto seqno = queue_->submit(kBatch);
  bool finished = seqno && (co_await queue_->wait(*seqno, kClearLimit));
  if (!finished) {
    base::logError("GPU: %s did not clear a %llu KB buffer's flat CCS; nothing is compressed "
                   "from now on.",
                   queue_->engine().name, static_cast<unsigned long long>(buffer.size() >> 10));
  }
  // Unmapping waits for the job, which may still read the batch where it did not finish.
  if (!finished || !(co_await vm_->unmap(kTarget, buffer.size())) ||
      !(co_await vm_->unmap(kBatch, batch->size()))) {
    broken_ = true;
    (void)batch.release();
    co_return false;
  }
  cleared = true;
  co_return true;
}
} // namespace desktop::intel_gpu
