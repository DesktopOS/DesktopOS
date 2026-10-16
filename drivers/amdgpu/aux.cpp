/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DisplayPort AUX channel
 *   Desktop Drivers
 **********************************************************/
#include "aux.h"

#include "dcn.h"

#include <chrono>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// The request's command nibble for a native AUX write and read.
constexpr uint8_t kNativeWrite = 0x8;
constexpr uint8_t kNativeRead = 0x9;

// The reply's command nibble.
constexpr uint8_t kReplyAck = 0x0;
constexpr uint8_t kReplyNack = 0x1;
constexpr uint8_t kReplyDefer = 0x2;

// AUX_REG_RW_CNTL_STATUS: who may drive the engine.
constexpr uint32_t kSoftwareMayAccess = 1;
constexpr uint32_t kMicrocontrollerMayAccess = 2;

// How long dcn10's engine waits for AUX_SW_DONE: SW_AUX_TIMEOUT_PERIOD_MULTIPLIER times
// AUX_TIMEOUT_PERIOD, polled every 10 us.
constexpr auto kDoneTimeout = std::chrono::microseconds(6 * 400);

// dce_aux.h's retry limits.
constexpr unsigned kMaxAttempts = 7;
constexpr unsigned kMaxTimeoutRetries = 2;
constexpr unsigned kMaxInvalidReplyRetries = 2;

// The most a native transfer carries.
constexpr size_t kMaxBytes = 16;

void relax() { asm volatile("pause"); }
} // namespace

Register AuxChannel::reg(const Register &first) const { return at(first, instance_, kAuxStride); }

const char *AuxChannel::describe(Result result) {
  switch (result) {
  case Result::kAck:
    return "acknowledged";
  case Result::kNack:
    return "refused";
  case Result::kDefer:
    return "deferred";
  case Result::kTimeout:
    return "timed out";
  case Result::kInvalidReply:
    return "an invalid reply";
  case Result::kDisconnected:
    return "hot plug detect low";
  case Result::kBusy:
    return "the engine was busy";
  }
  return "unknown";
}

// dal_ddc_open in AUX mode, then acquire_engine: the DDC pins handed to the AUX hardware in AUX pad
// mode, the engine enabled, and software given it unless the display microcontroller has it.
bool AuxChannel::acquire() {
  auto pins = at(kDcGpioDdcMask, instance_, kDdcStride);
  mmio_.modify(pins, kDdcClockMask | kDdcDataMask | kAuxPadMode, kAuxPadMode);

  auto status = (mmio_.read(reg(kAuxArbControl)) & kAuxRegRwCntlStatus) >> kAuxRegRwCntlStatusShift;
  if (status == kMicrocontrollerMayAccess) {
    return false;
  }
  mmio_.modify(reg(kAuxControl), 0, kAuxEnable);
  mmio_.modify(reg(kAuxArbControl), 0, kAuxSwUseRequest);
  status = (mmio_.read(reg(kAuxArbControl)) & kAuxRegRwCntlStatus) >> kAuxRegRwCntlStatusShift;
  if (status != kSoftwareMayAccess) {
    release();
    return false;
  }
  return true;
}

void AuxChannel::release() { mmio_.modify(reg(kAuxArbControl), kAuxSwUseRequest, kAuxSwDoneUsing); }

AuxChannel::Result AuxChannel::transfer(bool write, uint32_t address, std::span<uint8_t> data,
                                        size_t &replied) {
  replied = 0;
  if (!acquire()) {
    return Result::kBusy;
  }

  // clear_aux_error, then force_default_calibrate.
  mmio_.modify(kAuxnImpcal, 0, kAuxnCaloutErrorAck);
  mmio_.modify(kAuxnImpcal, kAuxnCaloutErrorAck, 0);
  mmio_.modify(kAuxpImpcal, 0, kAuxpCaloutErrorAck);
  mmio_.modify(kAuxpImpcal, kAuxpCaloutErrorAck, 0);
  mmio_.modify(kAuxnImpcal, 0, kAuxnImpcalEnable);
  mmio_.modify(kAuxnImpcal, kAuxnImpcalOverrideEnable, 0);
  mmio_.modify(kAuxpImpcal, 0, kAuxpImpcalOverrideEnable);
  mmio_.modify(kAuxpImpcal, kAuxpImpcalOverrideEnable, 0);

  // The last request's done status, acknowledged and seen to clear.
  mmio_.modify(reg(kAuxInterruptControl), 0, kAuxSwDoneAck);
  auto until = [this](bool done) {
    auto deadline = std::chrono::steady_clock::now() + kDoneTimeout;
    while (((mmio_.read(reg(kAuxSwStatus)) & kAuxSwDone) != 0) != done) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      relax();
    }
    return true;
  };
  (void)until(false);

  // The header's three bytes, the length less one, and a write's data.
  auto length = data.empty() ? 3u : 4u;
  if (write) {
    length += static_cast<uint32_t>(data.size());
  }
  mmio_.modify(reg(kAuxSwControl), kAuxSwStartDelay | kAuxSwWrBytes, length << kAuxSwWrBytesShift);
  auto byte = [this](uint8_t value, bool first) {
    mmio_.write(reg(kAuxSwData), (first ? kAuxSwAutoincrementDisable : 0) |
                                     (uint32_t{value} << kAuxSwDataByteShift));
  };
  byte(static_cast<uint8_t>(((write ? kNativeWrite : kNativeRead) << 4) | ((address >> 16) & 0xf)),
       true);
  byte(static_cast<uint8_t>(address >> 8), false);
  byte(static_cast<uint8_t>(address), false);
  if (!data.empty()) {
    byte(static_cast<uint8_t>(data.size() - 1), false);
  }
  if (write) {
    for (auto value : data) {
      byte(value, false);
    }
  }
  mmio_.modify(reg(kAuxSwControl), 0, kAuxSwGo);

  // get_channel_status.
  auto result = Result::kAck;
  if (!until(true)) {
    result = Result::kTimeout;
  } else {
    auto status = mmio_.read(reg(kAuxSwStatus));
    auto count = (status & kAuxSwReplyByteCount) >> kAuxSwReplyByteCountShift;
    if (status & kAuxSwHpdDiscon) {
      result = Result::kDisconnected;
    } else if (status & (kAuxSwRxTimeoutState | kAuxSwRxTimeout)) {
      result = Result::kTimeout;
    } else if ((status & (kAuxSwRxInvalidStop | kAuxSwRxRecvNoDet | kAuxSwRxRecvInvalidH |
                          kAuxSwRxRecvInvalidL)) ||
               !count) {
      result = Result::kInvalidReply;
    } else {
      // read_channel_reply: the buffer pointed at its first byte for reading, then the first
      // byte's command nibble and a read's data. As REG_UPDATE_SEQ_3 does, the register is read
      // once and the three fields written in turn: each read of AUX_SW_DATA moves the buffer's
      // index on, so reading it again between the writes would skip reply bytes.
      auto select = mmio_.read(reg(kAuxSwData)) & ~kAuxSwIndex;
      mmio_.write(reg(kAuxSwData), select);
      select |= kAuxSwAutoincrementDisable;
      mmio_.write(reg(kAuxSwData), select);
      select |= kAuxSwDataRw;
      mmio_.write(reg(kAuxSwData), select);
      auto command = ((mmio_.read(reg(kAuxSwData)) & kAuxSwDataByte) >> kAuxSwDataByteShift) >> 4;
      if (command == kReplyAck) {
        replied = count - 1;
        if (!write) {
          for (size_t i = 0; (i < replied) && (i < data.size()); ++i) {
            data[i] = static_cast<uint8_t>((mmio_.read(reg(kAuxSwData)) & kAuxSwDataByte) >>
                                           kAuxSwDataByteShift);
          }
        }
      } else {
        result = (command == kReplyDefer)  ? Result::kDefer
                 : (command == kReplyNack) ? Result::kNack
                                           : Result::kInvalidReply;
      }
    }
  }

  release();
  return result;
}

// dce_aux_transfer_with_retries for native transfers: a deferral is retried after a millisecond, a
// timeout or invalid reply after 400 us, a short read after 300 us, and a refusal is final.
bool AuxChannel::transferWithRetries(bool write, uint32_t address, std::span<uint8_t> data) {
  if (data.size() > kMaxBytes) {
    last_ = Result::kInvalidReply;
    return false;
  }
  unsigned timeouts = 0;
  unsigned invalid = 0;
  for (unsigned attempt = 0; attempt < kMaxAttempts; ++attempt) {
    size_t replied = 0;
    last_ = transfer(write, address, data, replied);
    switch (last_) {
    case Result::kAck:
      if (write || (replied == data.size())) {
        return true;
      }
      usleep(300);
      break;
    case Result::kDefer:
    case Result::kBusy:
      usleep(1000);
      break;
    case Result::kTimeout:
      if (++timeouts > kMaxTimeoutRetries) {
        return false;
      }
      usleep(400);
      break;
    case Result::kInvalidReply:
      if (++invalid > kMaxInvalidReplyRetries) {
        return false;
      }
      usleep(400);
      break;
    case Result::kNack:
    case Result::kDisconnected:
      return false;
    }
  }
  return false;
}

bool AuxChannel::read(uint32_t address, std::span<uint8_t> into) {
  return transferWithRetries(false, address, into);
}

bool AuxChannel::write(uint32_t address, std::span<const uint8_t> from) {
  uint8_t copy[kMaxBytes];
  if (from.size() > kMaxBytes) {
    last_ = Result::kInvalidReply;
    return false;
  }
  std::copy(from.begin(), from.end(), copy);
  return transferWithRetries(true, address, std::span<uint8_t>(copy, from.size()));
}
} // namespace desktop::amdgpu
