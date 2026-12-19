/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vdrm command framing
 *   Desktop Drivers
 **********************************************************/
#include "vdrm.h"

#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <cstring>
#include <exception>

namespace desktop::gpuservice {
namespace {

// Commands and their answers are 8-byte aligned (drm_context_init's ccmd_alignment).
constexpr uint32_t kCommandAlignment = 8;

// The largest response memory a client may ask for; virglrenderer allows up to 4 GB.
constexpr uint64_t kMaxResponseSize = 16ull << 20;

// The response memory is mapped in whole pages.
constexpr uint64_t kPageSize = 4096;
} // namespace

const base::Pageset *VdrmContext::mapResponses(uint64_t size, size_t sharedSize) {
  if (shared_ || (size < sharedSize) || (size > kMaxResponseSize) || (size % kPageSize)) {
    return nullptr;
  }
  try {
    responsePages_ = base::PagesetRef::create(static_cast<size_t>(size), kPagesetRevocable);
    responsePages_.alloc(0, static_cast<size_t>(size));
    responseMapping_ = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(size));
    auto *memory = reinterpret_cast<uint8_t *>(responseMapping_.map(
        responsePages_, static_cast<size_t>(size), MemoryPermissions::kReadWrite,
        MemoryCache::kWriteBack, 0, responseMapping_.start()));
    memset(memory, 0, static_cast<size_t>(size));
    shared_ = memory;
    // drm_context_get_shmem_blob: answers go after the fixed part, whose size the client learns
    // from here.
    reinterpret_cast<VdrmShared *>(memory)->rsp_mem_offset = static_cast<uint32_t>(sharedSize);
    responseMemory_ = memory + sharedSize;
    responseSize_ = static_cast<uint32_t>(size - sharedSize);
  } catch (const std::exception &) {
    responsePages_ = {};
    responseMapping_ = {};
    shared_ = nullptr;
    return nullptr;
  }
  return &responsePages_;
}

void VdrmContext::releaseResponses() {
  if (!shared_) {
    return;
  }
  shared_ = nullptr;
  responseMemory_ = nullptr;
  responseSize_ = 0;
  responseMapping_ = {};
  responsePages_.revoke();
  responsePages_ = {};
}

std::span<uint8_t> VdrmContext::answer(size_t size) {
  response_.assign(size, 0);
  auto &header = *reinterpret_cast<VdrmResponse *>(response_.data());
  header.len = static_cast<uint32_t>(size);
  return response_;
}

bool VdrmContext::writeResponse() {
  if (response_.empty()) {
    return true;
  }
  // drm_context_submit_cmd_dispatch: bounds checked against the response memory, and no longer
  // than the client said it would read, which it wrote in the answer's header.
  uint32_t length = static_cast<uint32_t>(response_.size());
  if (!shared_ || (responseOffset_ > responseSize_) || (length > responseSize_ - responseOffset_)) {
    return false;
  }
  auto *target = responseMemory_ + responseOffset_;
  uint32_t expected = 0;
  memcpy(&expected, target, sizeof(expected));
  length = std::min(length, expected);
  memcpy(target, response_.data(), length);
  memcpy(target, &length, sizeof(length));
  return true;
}

base::Async<bool> VdrmContext::runCommands(std::span<const uint8_t> bytes, uint32_t timeline,
                                           std::optional<uint32_t> &submitted) {
  std::vector<uint8_t> command;
  size_t offset = 0;
  while (bytes.size() - offset >= sizeof(VdrmRequest)) {
    VdrmRequest header;
    memcpy(&header, bytes.data() + offset, sizeof(header));
    if ((header.len > bytes.size() - offset) || (header.len < sizeof(header)) ||
        (header.len % kCommandAlignment) || (header.rsp_off % kCommandAlignment)) {
      base::logWarning("GPU context: a command of %u bytes is malformed.", header.len);
      co_return false;
    }
    auto expected = requestSize(header.cmd);
    if (!expected) {
      base::logWarning("GPU context: unknown command %u.", header.cmd);
      co_return false;
    }

    // A copy, zero-extended to the size this driver knows, so the client cannot change it while
    // it is read. Its answer, if it has one, goes where its header says.
    command.assign(std::max<size_t>(expected, header.len), 0);
    memcpy(command.data(), bytes.data() + offset, header.len);
    response_.clear();
    responseOffset_ = header.rsp_off;

    auto result = co_await runCommand(header, command.data(), timeline, submitted);
    if (result) {
      const auto &owner = this->owner();
      base::logWarning("GPU context for %s: command %u failed with %d.",
                       owner.empty() ? "a client" : owner.c_str(), header.cmd, result);
      co_return false;
    }
    if (!writeResponse()) {
      base::logWarning("GPU context: command %u's answer does not fit the response memory.",
                       header.cmd);
      co_return false;
    }
    if (shared_) {
      __atomic_store_n(&reinterpret_cast<VdrmShared *>(shared_)->seqno, header.seqno,
                       __ATOMIC_RELEASE);
    }
    offset += header.len;
  }
  co_return offset == bytes.size();
}
} // namespace desktop::gpuservice
