/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   TPM driver
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <base/system/systemcall.h>
#include <base/timer.h>
#include <chrono>
#include <memory>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// The two interfaces the TCG PC Client Platform TPM Profile (PTP) specification gives a TPM: the
// FIFO, whose registers take and give a message byte by byte, and the Command Response Buffer
// (CRB), whose registers point at a buffer for each. Either carries one whole command and its
// response; what the messages say is tpm.cpp's and its callers'. See drivers/tpm.md.
namespace desktop::tpm {

// The longest command or response carried, the usual TPM_PT_MAX_COMMAND_SIZE and RESPONSE_SIZE,
// and the length of the header each starts with: a tag, the message's size, and a code.
constexpr size_t kMaxMessage = 4096;
constexpr size_t kHeader = 10;

// Locality 0's page of registers, the only locality software after the firmware uses, of five.
constexpr size_t kLocalitySize = 0x1000;
constexpr size_t kLocalities = 5;

// How long each step may take, from the PTP's TIMEOUT_A for the locality and TIMEOUT_B for
// becoming ready. A command itself may take up to kCommandTimeout: the specification gives no
// bound, and a discrete TPM making an RSA key can take most of a minute.
constexpr auto kLocalityTimeout = std::chrono::milliseconds(750);
constexpr auto kReadyTimeout = std::chrono::seconds(2);
constexpr auto kCommandTimeout = std::chrono::seconds(120);

inline uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

inline uint32_t get32(const uint8_t *at) {
  return (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) |
         (static_cast<uint32_t>(at[2]) << 8) | at[3];
}

// A TPM's registers: `size` bytes mapped at `base`, which are at `address` in the machine.
struct Registers {
  volatile uint8_t *base = nullptr;
  uint64_t address = 0;
  size_t size = 0;

  uint8_t read8(size_t offset) const { return base[offset]; }
  void write8(size_t offset, uint8_t value) const { base[offset] = value; }
  uint32_t read32(size_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(base + offset);
  }
  void write32(size_t offset, uint32_t value) const {
    *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
  }
};

// What the TPM's registers say it is.
struct Identity {
  uint16_t vendor = 0;
  uint16_t device = 0;
  uint8_t revision = 0;
};

class Interface {
public:
  Interface(base::Executor &executor, std::string name, Registers registers)
      : executor_(executor), name_(std::move(name)), registers_(registers) {}
  virtual ~Interface() = default;
  Interface(const Interface &) = delete;
  Interface &operator=(const Interface &) = delete;

  // Finds the TPM and reads its identity. False, having said why, for one this cannot drive.
  virtual base::Async<bool> open() = 0;

  // One command and its response, taking locality 0 for it and giving it back. kInvalid for a
  // command longer than the TPM takes, kTimedOut if it did not follow the protocol in time, and
  // kUnexpected for a response that is not one.
  virtual base::Async<SystemCallError> exchange(const std::vector<uint8_t> &command,
                                                std::vector<uint8_t> &response) = 0;

  // The interface's name, for the log.
  virtual const char *kind() const = 0;

  const Identity &identity() const { return identity_; }

protected:
  base::Async<bool> sleep(std::chrono::nanoseconds delay) {
    if (!timer_.valid()) {
      timer_ = base::Timer::create();
    }
    timer_.setAfter(delay, delay / 4);
    co_return co_await base::Awaitable(executor_, timer_.handle()) == SystemCallError::kSuccess;
  }

  // Polls `done` until it holds or `limit` has passed, sleeping a tenth of the time so far between
  // reads, from 50 µs up to 20 ms.
  template <typename Done> base::Async<bool> poll(Done done, std::chrono::nanoseconds limit) {
    auto start = base::MonotonicClock::now();
    for (;;) {
      if (done()) {
        co_return true;
      }
      auto elapsed = base::MonotonicClock::now() - start;
      if (elapsed >= limit) {
        co_return done();
      }
      auto delay = std::clamp<std::chrono::nanoseconds>(elapsed / 10, std::chrono::microseconds(50),
                                                        std::chrono::milliseconds(20));
      if (!co_await sleep(delay)) {
        co_return false;
      }
    }
  }

  // Polls the register at `offset` until the bits in `mask` are `wanted`.
  base::Async<bool> wait(size_t offset, uint32_t mask, uint32_t wanted,
                         std::chrono::nanoseconds limit) {
    co_return co_await poll(
        [this, offset, mask, wanted] { return (registers_.read32(offset) & mask) == wanted; },
        limit);
  }

  base::Executor &executor_;
  std::string name_;
  Registers registers_;
  Identity identity_;

private:
  base::Timer timer_;
};

// Has the firmware start a command, by the TPM device's _DSM, for a TPM whose ACPI tables ask for
// that.
class FirmwareStart {
public:
  FirmwareStart(std::unique_ptr<base::rpc::Client> transport, std::string device)
      : transport_(std::move(transport)), acpi_(*transport_), device_(std::move(device)) {}

  base::Async<bool> start();

private:
  std::unique_ptr<base::rpc::Client> transport_;
  rpc::Acpi::Client acpi_;
  std::string device_;
};

std::unique_ptr<Interface> makeFifo(base::Executor &executor, std::string name,
                                    Registers registers);

// `controlArea` is where the firmware's TPM2 table puts the control area, or zero without one.
// `firmware` is null for a TPM its own register starts.
std::unique_ptr<Interface> makeCrb(base::Executor &executor, std::string name, Registers registers,
                                   uint64_t controlArea, std::unique_ptr<FirmwareStart> firmware);

// Whether the TPM's TPM_INTERFACE_ID says it is on the CRB.
bool saysCrb(const Registers &registers);
} // namespace desktop::tpm
