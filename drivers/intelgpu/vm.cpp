/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A GPU address space with its own page tables
 *   Desktop Drivers
 **********************************************************/
#include "vm.h"

#include "submission.h"

#include <atomic>
#include <base/log.h>
#include <cstring>
#include <utility>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// How long an unmapping waits for the VM's jobs.
constexpr auto kJobLimit = 5000ms;
} // namespace

std::optional<ppgtt::Page> Vm::TablePages::allocate() {
  auto buffer = memory_.allocatePages(ppgtt::kPage, "page table");
  if (!buffer) {
    return std::nullopt;
  }
  ppgtt::Page page{.entries = buffer->at<uint64_t>(0), .address = buffer->deviceAddress(0)};
  buffers_[page.address] = std::move(buffer);
  return page;
}

void Vm::TablePages::free(const ppgtt::Page &page) { buffers_.erase(page.address); }

void Vm::TablePages::flush(const ppgtt::Page &page) { writeBack(page.entries, ppgtt::kPage); }

Vm::Vm(Memory &memory, std::vector<Guc *> gucs, uint32_t asid, bool scratch)
    : gucs_(std::move(gucs)), asid_(asid), pages_(std::make_unique<TablePages>(memory)),
      tree_(*pages_, scratch) {}

std::unique_ptr<Vm> Vm::create(Memory &memory, std::vector<Guc *> gucs, uint32_t asid,
                               bool scratch) {
  auto vm = std::unique_ptr<Vm>(new Vm(memory, std::move(gucs), asid, scratch));
  if (!vm->tree_.valid()) {
    base::logError("GPU: could not allocate VM %u's page tables.", asid);
    return nullptr;
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return vm;
}

Vm::~Vm() {
  if (!queues_.empty()) {
    base::logError("GPU: VM %u ended with %zu contexts in it.", asid_, queues_.size());
  }
}

bool Vm::map(uint64_t address, const Buffer &buffer, size_t offset, size_t size, unsigned pat,
             bool readOnly) {
  if (ppgtt::coherence(pat) == ppgtt::Coherence::kReserved) {
    base::logError("GPU: VM %u refused a mapping at %llx with reserved PAT index %u.", asid_,
                   static_cast<unsigned long long>(address), pat);
    return false;
  }
  if ((offset % ppgtt::kPage) || (size % ppgtt::kPage) || (offset > buffer.size()) ||
      (size > buffer.size() - offset)) {
    base::logError("GPU: VM %u refused a mapping at %llx of %zu bytes from %zu of a %zu-byte "
                   "buffer.",
                   asid_, static_cast<unsigned long long>(address), size, offset, buffer.size());
    return false;
  }
  std::vector<uint64_t> pages(size / ppgtt::kPage);
  for (size_t page = 0; page < pages.size(); ++page) {
    pages[page] = buffer.deviceAddress(offset + page * ppgtt::kPage);
  }
  if (!tree_.map(address, pages, pat, readOnly)) {
    base::logError("GPU: VM %u could not map %zu bytes at %llx.", asid_, size,
                   static_cast<unsigned long long>(address));
    return false;
  }
  ++flushes_;
  // The entries before any job that reads them.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return true;
}

bool Vm::mapNull(uint64_t address, uint64_t size) {
  if (!tree_.mapNull(address, size)) {
    base::logError("GPU: VM %u could not map %llu bytes at %llx to nothing.", asid_,
                   static_cast<unsigned long long>(size), static_cast<unsigned long long>(address));
    return false;
  }
  ++flushes_;
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return true;
}

base::Async<bool> Vm::unmap(uint64_t address, uint64_t size) {
  // The jobs queued so far, each context's last.
  std::vector<std::pair<Queue *, uint32_t>> queued;
  for (auto *queue : queues_) {
    queued.emplace_back(queue, queue->submitted());
  }
  for (auto [queue, seqno] : queued) {
    if (!queue->finished(seqno) && !(co_await queue->wait(seqno, kJobLimit))) {
      base::logError("GPU: VM %u keeps its mapping at %llx, since %s's jobs in it did not finish.",
                     asid_, static_cast<unsigned long long>(address), queue->engine().name);
      co_return false;
    }
  }
  auto unmapped = tree_.unmap(address, size);
  if (!unmapped.split) {
    base::logError("GPU: VM %u had no memory to split a larger page at %llx, so all of it is "
                   "unmapped.",
                   asid_, static_cast<unsigned long long>(address));
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  bool invalidated = true;
  for (auto *guc : gucs_) {
    if (guc && !(co_await guc->invalidateVm(asid_, unmapped.start, unmapped.end))) {
      invalidated = false;
    }
  }
  // The tables the unmapping emptied, once no walk can go through them; where a GT may still hold
  // translations through them, they stay until the VM goes.
  if (invalidated) {
    for (const auto &page : unmapped.retired) {
      pages_->free(page);
    }
  }
  co_return invalidated;
}
} // namespace desktop::intel_gpu
