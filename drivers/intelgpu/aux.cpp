/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display AUX channel
 *   Desktop Drivers
 **********************************************************/
#include "aux.h"

#include <algorithm>
#include <base/clock.h>
#include <chrono>
#include <thread>

namespace desktop::intel_gpu {
namespace {
// XELPDP_DP_AUX_CH_CTL: send, the done and error bits written back to clear them, the longest
// timeout, the message size, the power request Xe2LPD keeps set across transactions, and the sync
// pulses intel_dp_aux_fw_sync_len and intel_dp_aux_sync_len give (18 and 32). Under Linux every
// request was started with 0xfe00023f, its size and the power request.
constexpr uint32_t kSendBusy = 1u << 31;
constexpr uint32_t kDone = 1u << 30;
constexpr uint32_t kInterrupt = 1u << 29;
constexpr uint32_t kTimeoutError = 1u << 28;
constexpr uint32_t kTimeoutMax = 3u << 26;
constexpr uint32_t kReceiveError = 1u << 25;
constexpr unsigned kSizeShift = 20;
constexpr uint32_t kSizeMask = 0x1fu << kSizeShift;
constexpr uint32_t kPowerRequest = 1u << 19;
constexpr uint32_t kSyncPulses = ((18u - 1) << 5) | (32u - 1);
constexpr uint32_t kSend = kSendBusy | kDone | kInterrupt | kTimeoutError | kTimeoutMax |
                           kReceiveError | kPowerRequest | kSyncPulses;

constexpr size_t kHeader = 4;
constexpr size_t kBareAddress = 3;
constexpr size_t kMaxMessage = 20;

// Request commands (drm_dp.h's DP_AUX_*).
constexpr uint8_t kI2cWrite = 0x0;
constexpr uint8_t kI2cRead = 0x1;
constexpr uint8_t kI2cMot = 0x4;
constexpr uint8_t kNativeWrite = 0x8;
constexpr uint8_t kNativeRead = 0x9;

// A reply's code in its first byte's high nibble: the native reply in its low two bits, the I2C
// reply in its high two.
constexpr uint8_t kNativeNack = 0x1;
constexpr uint8_t kNativeDefer = 0x2;
constexpr uint8_t kI2cNack = 0x4;
constexpr uint8_t kI2cDefer = 0x8;

// drm_dp_i2c_do_msg's 7 tries for a deferral, as drm_dp_dpcd_access's AuxChannel::kPatient, each
// after the 400 us the DP spec asks for between them.
constexpr unsigned kI2cTries = 7;
constexpr auto kRetryWait = std::chrono::microseconds(500);

void pause(std::chrono::microseconds time) {
  auto until = base::MonotonicClock::now() + time;
  while (base::MonotonicClock::now() < until) {
  }
}
} // namespace

bool AuxChannel::powered() const { return mmio_.read(control_) & kPowerRequest; }

void AuxChannel::setPower(bool on) {
  mmio_.modify(control_, on ? 0 : kPowerRequest, on ? kPowerRequest : 0);
}

int AuxChannel::transfer(std::span<const uint8_t> send, std::span<uint8_t> reply) {
  // Any transaction firmware or another request left running ends first.
  if (!mmio_.spin(control_, kSendBusy, 0, std::chrono::milliseconds(3))) {
    status_ = mmio_.read(control_);
    return -1;
  }

  // intel_dp_aux_xfer: five tries per request, a timeout retried at once and a receive error after
  // 400 us.
  for (unsigned attempt = 0; attempt < 5; ++attempt) {
    for (size_t at = 0; at < send.size(); at += 4) {
      uint32_t packed = 0;
      for (size_t byte = 0; byte < 4; ++byte) {
        packed <<= 8;
        packed |= (at + byte < send.size()) ? send[at + byte] : 0;
      }
      mmio_.write(data_ + static_cast<uint32_t>(at), packed);
    }
    mmio_.write(control_, kSend | (static_cast<uint32_t>(send.size()) << kSizeShift));
    uint32_t status = 0;
    if (!mmio_.spin(control_, kSendBusy, 0, std::chrono::milliseconds(10), &status)) {
      status_ = status;
      return -1;
    }
    status_ = status;
    mmio_.write(control_, status | kDone | kTimeoutError | kReceiveError);
    if (status & kTimeoutError) {
      continue;
    }
    if (status & kReceiveError) {
      pause(kRetryWait);
      continue;
    }
    if (!(status & kDone)) {
      continue;
    }
    auto received = (status & kSizeMask) >> kSizeShift;
    if (!received || (received > kMaxMessage)) {
      return -1;
    }
    received = std::min<uint32_t>(received, static_cast<uint32_t>(reply.size()));
    for (uint32_t at = 0; at < received; at += 4) {
      auto packed = mmio_.read(data_ + at);
      for (uint32_t byte = 0; (byte < 4) && (at + byte < received); ++byte) {
        reply[at + byte] = static_cast<uint8_t>(packed >> (24 - 8 * byte));
      }
    }
    return static_cast<int>(received);
  }
  return -1;
}

bool AuxChannel::request(uint8_t command, uint32_t address, std::span<uint8_t> data, bool write) {
  uint8_t send[kMaxMessage] = {static_cast<uint8_t>((command << 4) | ((address >> 16) & 0xf)),
                               static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                               static_cast<uint8_t>(data.empty() ? 0 : data.size() - 1)};
  size_t sent = data.empty() ? kBareAddress : kHeader;
  if (write) {
    std::copy(data.begin(), data.end(), send + kHeader);
    sent += data.size();
  }
  auto native = command & kNativeWrite;
  auto tries = native ? tries_ : std::min(tries_, kI2cTries);
  for (unsigned attempt = 0; attempt < tries; ++attempt) {
    uint8_t reply[kMaxMessage] = {};
    auto received = transfer(std::span(send, sent), std::span(reply, write ? 2 : data.size() + 1));
    if (received < 1) {
      pause(kRetryWait);
      continue;
    }
    auto code = reply[0] >> 4;
    if (code & kNativeDefer) {
      pause(kRetryWait);
      continue;
    }
    if (code & kNativeNack) {
      return false;
    }
    if (!native) {
      if (code & kI2cDefer) {
        pause(kRetryWait);
        continue;
      }
      if (code & kI2cNack) {
        return false;
      }
    }
    if (!write) {
      // A short read is the sink's to make; the rest is asked for again.
      auto got = static_cast<size_t>(received - 1);
      if (got < data.size()) {
        std::copy_n(reply + 1, got, data.begin());
        return request(command, address + (native ? static_cast<uint32_t>(got) : 0),
                       data.subspan(got), false);
      }
      std::copy_n(reply + 1, data.size(), data.begin());
    }
    return true;
  }
  return false;
}

bool AuxChannel::read(uint32_t address, std::span<uint8_t> into) {
  return !into.empty() && (into.size() <= 16) && request(kNativeRead, address, into, false);
}

bool AuxChannel::write(uint32_t address, std::span<const uint8_t> from) {
  uint8_t copy[16];
  if (from.empty() || (from.size() > sizeof(copy))) {
    return false;
  }
  std::copy(from.begin(), from.end(), copy);
  return request(kNativeWrite, address, std::span(copy, from.size()), true);
}

// drm_do_probe_ddc_edid's transaction: the segment pointer at 0x30 where `segment`, the offset
// written to the device, then 16 bytes at a time read with the transaction kept open (MOT), and a
// bare read without it to stop.
bool AuxChannel::i2cRead(uint8_t address, uint8_t offset, std::span<uint8_t> into, bool segment,
                         uint8_t at) {
  constexpr uint8_t kSegmentPointer = 0x30;
  if (segment) {
    uint8_t value = at;
    if (!request(kI2cWrite | kI2cMot, kSegmentPointer, std::span(&value, 1), true)) {
      return false;
    }
  }
  bool ok = request(kI2cWrite | kI2cMot, address, {}, true);
  ok = ok && request(kI2cWrite | kI2cMot, address, std::span(&offset, 1), true);
  ok = ok && request(kI2cRead | kI2cMot, address, {}, false);
  for (size_t done = 0; ok && (done < into.size()); done += 16) {
    ok = request(kI2cRead | kI2cMot, address,
                 into.subspan(done, std::min<size_t>(16, into.size() - done)), false);
  }
  // The stop goes out even after a failure, so the next transaction starts clean.
  (void)request(kI2cRead, address, {}, false);
  return ok;
}

std::vector<uint8_t> AuxChannel::readEdid() {
  constexpr uint8_t kDdc = 0x50;
  constexpr size_t kBlock = 128;
  constexpr unsigned kMaxExtensions = 7;
  std::vector<uint8_t> edid(kBlock);
  bool read = false;
  // drm_do_get_edid tries the base block up to four times.
  for (unsigned attempt = 0; (attempt < 4) && !read; ++attempt) {
    read = i2cRead(kDdc, 0, edid, false, 0);
  }
  if (!read) {
    return {};
  }
  auto extensions = std::min<unsigned>(edid[126], kMaxExtensions);
  for (unsigned block = 1; block <= extensions; ++block) {
    std::vector<uint8_t> bytes(kBlock);
    auto offset = static_cast<uint8_t>((block % 2) * kBlock);
    if (!i2cRead(kDdc, offset, bytes, block >= 2, static_cast<uint8_t>(block / 2))) {
      break;
    }
    edid.insert(edid.end(), bytes.begin(), bytes.end());
  }
  return edid;
}
} // namespace desktop::intel_gpu
