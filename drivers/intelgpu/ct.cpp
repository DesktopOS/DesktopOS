/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC's command transport
 *   Desktop Drivers
 **********************************************************/
#include "ct.h"

#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/timer.h>
#include <cstring>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

constexpr uint32_t kH2gDwords = CommandTransport::kH2gRingSize / 4;
constexpr uint32_t kG2hDwords = CommandTransport::kG2hRingSize / 4;
// The longest message either way (GUC_CTB_MSG_MAX_LEN).
constexpr uint32_t kMaxDwords = 256;
// How many failed fast requests are logged.
constexpr unsigned kLoggedFailures = 16;

// CIRC_SPACE: what the writer may fill without catching up with the reader.
uint32_t space(uint32_t tail, uint32_t head, uint32_t size) {
  return (head - tail - 1) & (size - 1);
}
} // namespace

guc::CtbDescriptor &CommandTransport::h2gDescriptor() const {
  return *buffer_.at<guc::CtbDescriptor>(kH2gDescriptor);
}
guc::CtbDescriptor &CommandTransport::g2hDescriptor() const {
  return *buffer_.at<guc::CtbDescriptor>(kG2hDescriptor);
}
uint32_t *CommandTransport::h2gRing() const { return buffer_.at<uint32_t>(kH2gRing); }
uint32_t *CommandTransport::g2hRing() const { return buffer_.at<uint32_t>(kG2hRing); }

void CommandTransport::reset() {
  std::memset(buffer_.bytes(), 0, kSize);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  h2gTail_ = 0;
  g2hHead_ = 0;
  broken_ = false;
  enabled_ = false;
  pending_.clear();
}

std::pair<uint32_t, uint32_t> CommandTransport::requestsRead() const {
  return {reinterpret_cast<volatile uint32_t &>(h2gDescriptor().head), h2gTail_};
}

void CommandTransport::notify() {
  gt_.write(gt_.media() ? gt::kMediaGucHostInterrupt : gt::kGucHostInterrupt, 0);
}

bool CommandTransport::write(std::span<const uint32_t> action, uint32_t type, uint16_t fence) {
  auto &descriptor = h2gDescriptor();
  if (broken_ || descriptor.status) {
    if (!broken_) {
      base::logError("%s: the GuC's request ring reports status %x.", gt_.name(),
                     descriptor.status);
    }
    broken_ = true;
    return false;
  }
  auto dwords = static_cast<uint32_t>(action.size()) + 1;
  auto *ring = h2gRing();
  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    auto head = reinterpret_cast<volatile uint32_t &>(descriptor.head);
    if (h2gTail_ + dwords > kH2gDwords) {
      // xe fills the end with zeros, which the GuC skips, and starts again at the beginning.
      if (space(h2gTail_, head, kH2gDwords) < kH2gDwords - h2gTail_) {
        return false;
      }
      std::memset(ring + h2gTail_, 0, (kH2gDwords - h2gTail_) * 4);
      h2gTail_ = 0;
      std::atomic_thread_fence(std::memory_order_seq_cst);
      reinterpret_cast<volatile uint32_t &>(descriptor.tail) = h2gTail_;
      continue;
    }
    if (space(h2gTail_, head, kH2gDwords) < dwords) {
      return false;
    }
    ring[h2gTail_] = guc::ctbHeader(fence, static_cast<uint32_t>(action.size()));
    ring[h2gTail_ + 1] = (guc::kOriginHost << 31) | (type << 28) | (action[0] & 0x0fffffff);
    for (size_t index = 1; index < action.size(); ++index) {
      ring[h2gTail_ + 1 + index] = action[index];
    }
    h2gTail_ = (h2gTail_ + dwords) % kH2gDwords;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    reinterpret_cast<volatile uint32_t &>(descriptor.tail) = h2gTail_;
    notify();
    return true;
  }
  return false;
}

bool CommandTransport::post(std::span<const uint32_t> action) {
  if (!enabled_ || action.empty() || (action.size() >= kMaxDwords)) {
    return false;
  }
  return write(action, guc::kTypeFastRequest, ++fence_);
}

base::Task CommandTransport::wakeAt(base::MonotonicClock::time_point when) {
  auto timer = base::Timer::create();
  timer.set(when);
  (void)co_await base::Awaitable(executor_, timer.handle());
  answered_.notify();
}

base::Async<std::optional<uint32_t>> CommandTransport::request(std::span<const uint32_t> action,
                                                               std::vector<uint32_t> *response,
                                                               std::chrono::milliseconds limit) {
  auto code = action.empty() ? 0 : guc::hxgAction(action[0]);
  if (!enabled_ || action.empty() || (action.size() >= kMaxDwords)) {
    base::logError("%s: no command transport for GuC request %04x.", gt_.name(), code);
    co_return std::nullopt;
  }
  auto deadline = base::MonotonicClock::now() + limit;
  for (unsigned attempt = 0;; ++attempt) {
    auto fence = ++fence_;
    pending_[fence] = Pending{};
    if (!write(action, guc::kTypeRequest, fence)) {
      pending_.erase(fence);
      base::logError("%s: the GuC's request ring has no room for request %04x.", gt_.name(), code);
      co_return std::nullopt;
    }
    executor_.spawn(wakeAt(deadline));
    while (!pending_[fence].answered && (base::MonotonicClock::now() < deadline)) {
      co_await answered_;
    }
    if (!pending_[fence].answered) {
      // Read the ring in case the GuC answered without an interrupt reaching the driver.
      receive();
      if (pending_[fence].answered) {
        base::logWarning("%s: the GuC answered request %04x, but no interrupt said so (%llu "
                         "interrupts so far).",
                         gt_.name(), code, static_cast<unsigned long long>(interrupts_));
      }
    }
    auto pending = std::move(pending_[fence]);
    pending_.erase(fence);
    if (!pending.answered) {
      base::logError("%s: the GuC did not answer request %04x within %lld ms (request ring head "
                     "%u tail %u, %llu messages and %llu interrupts so far).",
                     gt_.name(), code, static_cast<long long>(limit.count()), h2gDescriptor().head,
                     h2gTail_, static_cast<unsigned long long>(received_),
                     static_cast<unsigned long long>(interrupts_));
      co_return std::nullopt;
    }
    if (pending.retry && (attempt < 8) && (base::MonotonicClock::now() < deadline)) {
      continue;
    }
    auto type = guc::hxgType(pending.header);
    if (type == guc::kTypeFailure) {
      base::logError("%s: the GuC refused request %04x with error %x (hint %x).", gt_.name(), code,
                     guc::failureError(pending.header), guc::failureHint(pending.header));
      co_return std::nullopt;
    }
    if (type != guc::kTypeSuccess) {
      base::logError("%s: the GuC answered request %04x with %08x.", gt_.name(), code,
                     pending.header);
      co_return std::nullopt;
    }
    if (response) {
      *response = std::move(pending.payload);
    }
    co_return guc::hxgData0(pending.header);
  }
}

void CommandTransport::receive() {
  auto &descriptor = g2hDescriptor();
  if (broken_) {
    return;
  }
  if (auto status = reinterpret_cast<volatile uint32_t &>(descriptor.status);
      status & ~guc::kCtbStatusDisabled) {
    base::logError("%s: the GuC's message ring reports status %x.", gt_.name(), status);
    broken_ = true;
    return;
  }
  auto *ring = g2hRing();
  bool woke = false;
  while (true) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    auto tail = reinterpret_cast<volatile uint32_t &>(descriptor.tail);
    if ((tail >= kG2hDwords) || (tail == g2hHead_)) {
      break;
    }
    auto available = (tail + kG2hDwords - g2hHead_) % kG2hDwords;
    auto header = ring[g2hHead_];
    auto dwords = guc::ctbDwords(header) + 1;
    if ((dwords > available) || (dwords < 2)) {
      base::logError("%s: the GuC's message ring holds a %u-dword message with %u available.",
                     gt_.name(), dwords, available);
      broken_ = true;
      break;
    }
    std::vector<uint32_t> message(dwords - 1);
    for (uint32_t index = 0; index < dwords - 1; ++index) {
      message[index] = ring[(g2hHead_ + 1 + index) % kG2hDwords];
    }
    g2hHead_ = (g2hHead_ + dwords) % kG2hDwords;
    reinterpret_cast<volatile uint32_t &>(descriptor.head) = g2hHead_;
    ++received_;

    auto hxg = message[0];
    auto type = guc::hxgType(hxg);
    if ((type == guc::kTypeSuccess) || (type == guc::kTypeFailure) || (type == guc::kTypeBusy) ||
        (type == guc::kTypeRetry)) {
      auto found = pending_.find(static_cast<uint16_t>(guc::ctbFence(header)));
      if (found == pending_.end()) {
        if ((type == guc::kTypeFailure) && (loggedFailures_++ < kLoggedFailures)) {
          base::logError("%s: the GuC refused fast request %u with error %x (hint %x).", gt_.name(),
                         guc::ctbFence(header), guc::failureError(hxg), guc::failureHint(hxg));
        }
        continue;
      }
      if (type == guc::kTypeBusy) {
        continue;
      }
      found->second.answered = true;
      found->second.retry = (type == guc::kTypeRetry);
      found->second.header = hxg;
      found->second.payload.assign(message.begin() + 1, message.end());
      woke = true;
      continue;
    }
    if (onMessage) {
      onMessage(message);
    }
  }
  if (woke) {
    answered_.notify();
  }
}
} // namespace desktop::intel_gpu
