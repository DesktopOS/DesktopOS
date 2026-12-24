/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   TPM driver
 *   Desktop Drivers
 **********************************************************/
#include "interface.h"

#include <base/log.h>

// The FIFO interface, which TIS 1.3 defined before the PTP did: a discrete TPM's, QEMU's tpm-tis on
// the PC, and its tpm-tis-device on the virt board.
namespace desktop::tpm {
namespace {

// Locality 0's registers.
constexpr size_t kAccess = 0x00;
constexpr size_t kStatus = 0x18;
constexpr size_t kDataFifo = 0x24;
constexpr size_t kVendorDevice = 0xf00;
constexpr size_t kRevision = 0xf04;

// TPM_ACCESS.
constexpr uint8_t kAccessValid = 0x80;
constexpr uint8_t kAccessActive = 0x20;
constexpr uint8_t kAccessRequest = 0x02;

// TPM_STS: its low byte, then the burst count in the next two.
constexpr uint32_t kStatusValid = 0x80;
constexpr uint32_t kCommandReady = 0x40;
constexpr uint32_t kGo = 0x20;
constexpr uint32_t kDataAvailable = 0x10;
constexpr uint32_t kExpect = 0x08;

// How long stsValid may take: the PTP's 200 ms TIMEOUT_C raised to its TIMEOUT_A, as Linux allows
// slow parts.
constexpr auto kValidTimeout = std::chrono::milliseconds(750);

class Fifo : public Interface {
public:
  using Interface::Interface;

  base::Async<bool> open() override {
    auto identity = registers_.read32(kVendorDevice);
    if (!identity || (identity == ~0u)) {
      base::logInfo("Declining %s: no TPM answers there.", name_.c_str());
      co_return false;
    }
    identity_ = {.vendor = static_cast<uint16_t>(identity),
                 .device = static_cast<uint16_t>(identity >> 16),
                 .revision = registers_.read8(kRevision)};
    co_return true;
  }

  const char *kind() const override { return "FIFO"; }

  // One exchange over the FIFO, in the PTP's order: the locality, commandReady, the command in
  // bursts with Expect checked before and after its last byte, tpmGo, then the response once
  // dataAvail says it is there, and commandReady again, which ends the command, and the locality
  // given back.
  base::Async<SystemCallError> exchange(const std::vector<uint8_t> &command,
                                        std::vector<uint8_t> &response) override {
    response.clear();
    registers_.write8(kAccess, kAccessRequest);
    if (!co_await poll(
            [this] {
              return (registers_.read8(kAccess) & (kAccessValid | kAccessActive)) ==
                     (kAccessValid | kAccessActive);
            },
            kLocalityTimeout)) {
      base::logWarning("%s did not give locality 0.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }

    auto status = co_await send(command);
    if (status == SystemCallError::kSuccess) {
      status = co_await receive(response);
    }
    registers_.write8(kStatus, kCommandReady);
    registers_.write8(kAccess, kAccessActive);
    co_return status;
  }

private:
  uint32_t burstCount() const { return (registers_.read32(kStatus) >> 8) & 0xffff; }

  base::Async<SystemCallError> send(const std::vector<uint8_t> &command) {
    registers_.write8(kStatus, kCommandReady);
    if (!co_await wait(kStatus, kCommandReady, kCommandReady, kReadyTimeout)) {
      base::logWarning("%s did not become ready for a command.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }

    size_t at = 0;
    while (at + 1 < command.size()) {
      auto burst = burstCount();
      if (!burst) {
        if (!co_await poll([this] { return burstCount() != 0; }, kValidTimeout)) {
          co_return SystemCallError::kTimedOut;
        }
        continue;
      }
      auto count = std::min<size_t>(burst, command.size() - 1 - at);
      for (size_t i = 0; i < count; ++i) {
        registers_.write8(kDataFifo, command[at++]);
      }
    }
    if (!co_await wait(kStatus, kStatusValid | kExpect, kStatusValid | kExpect, kValidTimeout)) {
      base::logWarning("%s stopped expecting a command before its last byte.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }
    registers_.write8(kDataFifo, command.back());
    if (!co_await wait(kStatus, kStatusValid | kExpect, kStatusValid, kValidTimeout)) {
      base::logWarning("%s expected more of a command than was sent.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }
    registers_.write8(kStatus, kGo);
    co_return SystemCallError::kSuccess;
  }

  // Reads `count` more bytes of the response in bursts.
  base::Async<bool> read(std::vector<uint8_t> &into, size_t count) {
    while (count) {
      auto burst = burstCount();
      if (!burst) {
        if (!co_await poll([this] { return burstCount() != 0; }, kValidTimeout)) {
          co_return false;
        }
        continue;
      }
      auto taken = std::min<size_t>(burst, count);
      for (size_t i = 0; i < taken; ++i) {
        into.push_back(registers_.read8(kDataFifo));
      }
      count -= taken;
    }
    co_return true;
  }

  base::Async<SystemCallError> receive(std::vector<uint8_t> &response) {
    if (!co_await wait(kStatus, kStatusValid | kDataAvailable, kStatusValid | kDataAvailable,
                       kCommandTimeout)) {
      base::logWarning("%s did not answer a command in time.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }
    if (!co_await read(response, kHeader)) {
      co_return SystemCallError::kTimedOut;
    }
    auto size = get32(response.data() + 2);
    if ((size < kHeader) || (size > kMaxMessage)) {
      base::logWarning("%s answered with a response of %u bytes.", name_.c_str(), size);
      co_return SystemCallError::kUnexpected;
    }
    if (!co_await read(response, size - kHeader)) {
      co_return SystemCallError::kTimedOut;
    }
    if (!co_await wait(kStatus, kStatusValid, kStatusValid, kValidTimeout) ||
        (registers_.read32(kStatus) & kDataAvailable)) {
      base::logWarning("%s had more to say than its response's size.", name_.c_str());
      co_return SystemCallError::kUnexpected;
    }
    co_return SystemCallError::kSuccess;
  }
};
} // namespace

std::unique_ptr<Interface> makeFifo(base::Executor &executor, std::string name,
                                    Registers registers) {
  return std::make_unique<Fifo>(executor, std::move(name), registers);
}
} // namespace desktop::tpm
