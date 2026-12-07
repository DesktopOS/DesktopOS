/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC's command transport
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt.h"
#include "guc_abi.h"
#include "memory.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace desktop::intel_gpu {

// A GuC's command transport buffers, as xe_guc_ct uses them: a ring of requests to the GuC (H2G),
// each with a fence its answer repeats, and a ring of the GuC's answers and its own requests and
// events (G2H), read when the GuC interrupts. Both rings and their descriptors live in one buffer,
// laid out by the constants below.
class CommandTransport {
public:
  static constexpr size_t kH2gDescriptor = 0;
  static constexpr size_t kG2hDescriptor = 0x800;
  static constexpr size_t kH2gRing = 0x1000;
  static constexpr size_t kH2gRingSize = 16 * 1024;
  static constexpr size_t kG2hRing = kH2gRing + kH2gRingSize;
  static constexpr size_t kG2hRingSize = 128 * 1024;
  static constexpr size_t kSize = kG2hRing + kG2hRingSize;

  CommandTransport(base::Executor &executor, Gt &gt, const Buffer &buffer)
      : executor_(executor), gt_(gt), buffer_(buffer), answered_(executor) {}

  // Empties both rings, as before the GuC is told where they are.
  void reset();
  // Whether CONTROL_CTB enabled them; requests wait for it.
  void setEnabled(bool enabled) { enabled_ = enabled; }

  // Sends `action` (the action, with any DATA0 in bits 16 to 27, then its data) and waits up to
  // `limit` for the answer, as xe_guc_ct_send_recv does. DATA0 of a success, with the rest of the
  // answer in `response` when given; otherwise nothing after logging.
  base::Async<std::optional<uint32_t>>
  request(std::span<const uint32_t> action, std::vector<uint32_t> *response = nullptr,
          std::chrono::milliseconds limit = std::chrono::milliseconds(1000));

  // Sends `action` as a fast request, which the GuC answers only if it fails. False if the ring
  // has no room or the transport is not enabled.
  bool post(std::span<const uint32_t> action);

  // Takes every message the GuC has written, after its interrupt.
  void receive();

  // Tells the GuC again that the ring holds requests, in case it missed being told.
  void remind() { notify(); }
  // Where in the request ring the GuC has read to, and where the driver has written to: the same
  // once it has taken every request.
  std::pair<uint32_t, uint32_t> requestsRead() const;

  // Called for each request or event the GuC sends: its HXG message, the header first.
  std::function<void(std::span<const uint32_t> message)> onMessage;

  uint64_t received() const { return received_; }
  uint64_t interruptsSeen() const { return interrupts_; }
  void countInterrupt() { ++interrupts_; }

private:
  struct Pending {
    bool answered = false;
    bool retry = false;
    uint32_t header = 0;
    std::vector<uint32_t> payload;
  };

  guc::CtbDescriptor &h2gDescriptor() const;
  guc::CtbDescriptor &g2hDescriptor() const;
  uint32_t *h2gRing() const;
  uint32_t *g2hRing() const;
  // Writes one message, wrapping first if it would not fit before the ring's end. False if there
  // is no room.
  bool write(std::span<const uint32_t> action, uint32_t type, uint16_t fence);
  void notify();
  base::Task wakeAt(base::MonotonicClock::time_point when);

  base::Executor &executor_;
  Gt &gt_;
  const Buffer &buffer_;
  base::Waiters answered_;
  bool enabled_ = false;
  bool broken_ = false;
  uint32_t h2gTail_ = 0;
  uint32_t g2hHead_ = 0;
  uint16_t fence_ = 0;
  std::map<uint16_t, Pending> pending_;
  uint64_t received_ = 0;
  uint64_t interrupts_ = 0;
  unsigned loggedFailures_ = 0;
};
} // namespace desktop::intel_gpu
