/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SoundWire manager on Intel's audio controllers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <span>
#include <vector>

// One SoundWire link of an Intel audio controller: the Cadence manager in its registers, driven as
// the bus's only manager, with every command and status polled. Peripheral registers are bytes;
// those from 0x8000 are reached through the peripheral's page registers, which the manager sets
// as a command needs them. See drivers/intelaudio/README.md#soundwire.
namespace desktop::intelaudio {
class SoundWire {
public:
  static constexpr uint8_t kBroadcast = 15;

  // `link` maps the link's registers: Intel's shim at 0, the Cadence manager at 0x100, its IP
  // registers at 0x4100, and Intel's vendor-specific shim at 0x6000. `clock` is the manager's
  // clock in hertz, which the bus runs at half of.
  SoundWire(base::Executor &executor, volatile uint8_t *link, uint32_t clock);

  // Puts the manager through a reset and starts the bus: frames of 50 rows and 8 columns at
  // 48 kHz, so one command a frame.
  base::Async<bool> start();

  // Numbers the unnumbered peripheral whose ID is `id` (the 48 bits its DEVID registers hold, with
  // the version ignored) `number`, waiting up to `patience` microseconds for one to attach.
  base::Async<bool> enumerate(uint64_t id, uint8_t number, uint64_t patience);

  // Whether peripheral `number` reports itself attached, and waits up to `patience` for it to be
  // attached or gone. A peripheral that has gone forgets its number and its page.
  bool attached(uint8_t number) const;
  base::Async<bool> waitAttached(uint8_t number, bool attached, uint64_t patience);

  // Peripheral registers. Each byte is a command of its own; a 32-bit register is four bytes,
  // least significant first, as Cirrus Logic's parts lay them out. Writes of several registers
  // go out together.
  base::Async<uint8_t> read8(uint8_t device, uint32_t address);
  base::Async<bool> write8(uint8_t device, uint32_t address, uint8_t value);
  base::Async<uint32_t> read32(uint8_t device, uint32_t address);
  base::Async<bool> write32(uint8_t device, uint32_t address, uint32_t value);
  struct Register {
    uint32_t address, value;
  };
  base::Async<bool> write32(uint8_t device, std::span<const Register> registers);

  // One stream from a manager data port to a peripheral's sink port, as Linux's bus places a lone
  // stereo stream in a frame of 8 columns: one sample interval a frame, the samples in column 7
  // from row 1.
  struct Stream {
    uint8_t managerPort = 0, device = 0, peripheralPort = 0;
    uint8_t channels = 0, wordLength = 0;
  };
  // Sets the ports up in the bank not in use and switches to it, then has the peripheral prepare
  // its port; enable turns the channels on the same way, and disable off in both banks, and
  // unprepares the port.
  base::Async<bool> prepare(const Stream &stream);
  base::Async<bool> enable(const Stream &stream);
  base::Async<bool> disable(const Stream &stream);

  // Stops the manager answering: a reset, after which start must be called again.
  void stop();

private:
  struct Command {
    uint8_t device;
    bool write;
    uint32_t address;
    uint8_t value;
  };
  // Sends the commands, eight to a batch, after the page writes each needs, and reads each reply
  // into `value`. A command not acknowledged fails, except a broadcast write's, which no
  // peripheral need acknowledge. `ssp` marks the last one to go out with a stream
  // synchronization point, as a bank switch must.
  base::Async<bool> transfer(std::span<Command> commands, bool ssp = false);
  base::Async<bool> batch(std::span<const uint32_t> words, std::span<Command *const> replies);
  base::Async<bool> updateConfiguration();
  base::Async<bool> bankSwitch();
  base::Async<bool> programPorts(const Stream &stream, bool enabled);

  template <typename T> T read(size_t offset) const {
    return *reinterpret_cast<volatile const T *>(link_ + offset);
  }
  template <typename T> void write(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(link_ + offset) = value;
  }

  base::Executor &executor_;
  volatile uint8_t *link_;
  uint32_t clock_;
  // The bank the bus runs from; the other is the one programmed for a change.
  unsigned bank_ = 0;
  // The page each numbered peripheral's page registers hold, or none.
  std::array<uint32_t, 16> page_{};
  std::array<bool, 16> paged_{};
  bool bankWarned_ = false;
};
} // namespace desktop::intelaudio
