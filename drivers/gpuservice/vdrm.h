/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vdrm command framing
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "backend.h"

#include <base/async.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::gpuservice {

// The headers Mesa's vdrm frames a native context's commands and their answers with, as drm_hw.h
// (external/mesa/src/virtio/virtio-gpu) lays them out: each command starts with a VdrmRequest
// (vdrm_ccmd_req), each answer with a VdrmResponse (vdrm_ccmd_rsp), and the response memory with a
// VdrmShared (vdrm_shmem), which the protocol's shared header extends. Commands and answers are
// 8-byte aligned.
struct VdrmRequest {
  uint32_t cmd;
  // The command's length in bytes, this header included.
  uint32_t len;
  uint32_t seqno;
  // Where the answer goes, from where answers start in the response memory.
  uint32_t rsp_off;
};

struct VdrmResponse {
  // The answer's length in bytes, this header included. The client writes how much it will read
  // here before submitting the command.
  uint32_t len;
};

struct VdrmShared {
  // The sequence number of the last command the driver ran.
  uint32_t seqno;
  // Where answers start: just after the protocol's shared header.
  uint32_t rsp_mem_offset;
};

// A context whose commands are framed as vdrm frames them, as both native-context protocols' are:
// its response memory, the blob with ID 0, which starts with the protocol's shared header, and the
// running of a submission's commands one at a time, each answer copied to where its command asked,
// as virglrenderer's drm_context_submit_cmd_dispatch does. The protocol says what its commands are
// and carries each out.
class VdrmContext : public BackendContext {
public:
  const base::Pageset *responsePages() const override {
    return shared_ ? &responsePages_ : nullptr;
  }
  void releaseResponses() override;

protected:
  // `alignment` is what the lengths of the protocol's commands and the places of their answers are
  // multiples of, as drm_context_init's ccmd_alignment is in virglrenderer.
  explicit VdrmContext(uint32_t alignment = 8) : alignment_(alignment) {}

  // Maps `size` bytes of response memory, zeroed, whose first `sharedSize` are the protocol's
  // shared header; its VdrmShared tells the client that answers start after it. Null if there is
  // already one, the size is out of range or there is no memory.
  const base::Pageset *mapResponses(uint64_t size, size_t sharedSize);

  // The protocol's shared header, or null if there is no response memory.
  uint8_t *sharedHeader() const { return shared_; }

  // Runs the commands in `bytes` one at a time through runCommand, which is given `timeline` and
  // `submitted`, storing each one's sequence number in the shared header once it has run. False if
  // a command is malformed or unknown, fails, or its answer does not fit the response memory; those
  // before it have taken effect.
  base::Async<bool> runCommands(std::span<const uint8_t> bytes, uint32_t timeline,
                                std::optional<uint32_t> &submitted);

  // The size of `command`'s request as this driver knows it, or zero for a command it does not
  // know. A shorter request is zero-extended, as virglrenderer does for an older client.
  virtual uint32_t requestSize(uint32_t command) const = 0;

  // Carries out one command: `header`, and `command`, a copy of the whole request, at least
  // requestSize long, which the client cannot change. Zero, or a negative errno that stops the
  // submission. A command that submits work on `timeline` sets `submitted` to its sequence.
  virtual base::Async<int> runCommand(const VdrmRequest &header, const uint8_t *command,
                                      uint32_t timeline, std::optional<uint32_t> &submitted) = 0;

  // The application a failed command is logged for, or empty.
  virtual const std::string &owner() const = 0;

  // The answer to the command being run: `size` zeroed bytes headed by a VdrmResponse holding their
  // length, copied to the response memory once the command has run.
  std::span<uint8_t> answer(size_t size);
  template <typename T> T &answer() { return *reinterpret_cast<T *>(answer(sizeof(T)).data()); }

private:
  // Copies the answer to the response memory. False if it does not fit there.
  bool writeResponse();

  const uint32_t alignment_;
  base::Pageset responsePages_;
  base::Vmar responseMapping_;
  uint8_t *shared_ = nullptr;
  uint8_t *responseMemory_ = nullptr;
  uint32_t responseSize_ = 0;
  std::vector<uint8_t> response_;
  uint32_t responseOffset_ = 0;
};
} // namespace desktop::gpuservice
