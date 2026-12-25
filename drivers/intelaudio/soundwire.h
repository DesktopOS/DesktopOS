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
#include <base/waiters.h>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common.h"

// One SoundWire link of an Intel audio controller: the Cadence manager in its registers, in the
// multi-manager mode Linux uses, so that bank switches go out at the links' hardware sync. Commands
// complete on the manager's receive interrupt. Peripherals attach, detach and alert through its
// peripheral status interrupt, which a task of its own handles: an unnumbered peripheral is
// numbered by its ID, a numbered one has its control port set up as it attaches, and its alerts
// are taken and passed on. Peripheral registers are bytes; those from 0x8000 are reached through
// the peripheral's page registers. See drivers/intelaudio/README.md#soundwire.
namespace desktop::intelaudio {
class SoundWire {
public:
  static constexpr uint8_t kBroadcast = 15, kDevices = 11;
  // The interrupts of a peripheral's control port it may enable: parity errors and bus clashes it
  // saw, and its own, implementation-defined ones, which come to its alert.
  static constexpr uint8_t kParityInterrupt = 1, kBusClashInterrupt = 2, kOwnInterrupt = 4;

  // A peripheral on the bus, told of what it reports. Both calls run in the status task, which
  // handles nothing else meanwhile: they may use the bus, but must not wait for a peripheral's
  // status to change.
  class Peripheral {
  public:
    virtual ~Peripheral() = default;
    // It attached and its control port was set up: after the bus reset start begins with, after a
    // reset of its own, or after falling off the bus.
    virtual base::Async<bool> attached() = 0;
    // Its own interrupt, which the manager clears once this returns.
    virtual base::Async<bool> alert() = 0;
  };

  // `link` maps the link's registers: Intel's shim at 0, the Cadence manager at 0x100, its IP
  // registers at 0x4100, and Intel's vendor-specific shim at 0x6000. `sync` is the multi-link
  // capability's LSYNC register for the SoundWire links, of which this is sublink `sublink`, or
  // null where the links have no hardware sync, and then the manager runs as its bus's only one.
  // `clock` is the manager's clock in hertz, which the bus runs at half of.
  SoundWire(base::Executor &executor, volatile uint8_t *link, volatile uint8_t *sync,
            unsigned sublink, uint32_t clock);

  // `peripheral`, whose ID is `id` (the 48 bits its DEVID registers hold, the version ignored), is
  // numbered `number`, 1 to 11, as it attaches. `interrupts` is what its SCP_INTMASK1 enables,
  // and `wakes` whether it may wake the bus while the clock is stopped.
  void add(uint64_t id, uint8_t number, uint8_t interrupts, bool wakes, Peripheral &peripheral);
  // Called with each number as it is given, for the controller to list it among the link's wake
  // sources.
  std::function<void(uint8_t)> numbered;

  // Programs the manager, turns its interrupts on and resets the bus: frames of 50 rows and 8
  // columns at 48 kHz, one command a frame. The link must be powered. The manager is put through a
  // reset of its own first, unless its clock was stopped. Every peripheral then attaches
  // unnumbered, and the status task numbers it. A manager that kept its clock stopped through the
  // link's power-down restarts its clock instead, and its peripherals stay numbered.
  base::Async<bool> start();
  bool running() const { return running_; }

  // Takes what the manager reports, from the controller's interrupt: replies to commands, and
  // peripherals' changes, which go to the status task.
  void interrupt();

  // Whether peripheral `number` is attached with its control port set up, and how many times it
  // has been. waitAttached waits up to `patience` microseconds for it to be, having attached more
  // than `after` times, which a peripheral that resets itself is waited for with.
  bool attached(uint8_t number) const;
  uint32_t attachments(uint8_t number) const { return devices_[number].attachments; }
  base::Async<bool> waitAttached(uint8_t number, uint64_t patience, uint32_t after = 0);

  // Peripheral registers. Each byte is a command of its own; a 32-bit register is four bytes,
  // least significant first, as Cirrus Logic's parts lay them out. Writes of several registers
  // go out together. A command a peripheral does not acknowledge fails.
  base::Async<uint8_t> read8(uint8_t device, uint32_t address);
  base::Async<bool> write8(uint8_t device, uint32_t address, uint8_t value);
  base::Async<uint32_t> read32(uint8_t device, uint32_t address);
  base::Async<bool> write32(uint8_t device, uint32_t address, uint32_t value);
  struct Register {
    uint32_t address, value;
  };
  base::Async<bool> write32(uint8_t device, std::span<const Register> registers);

  // A stream between a manager data port and a peripheral's, from the peripheral if it `records`:
  // one sample interval a frame, the samples in `column` of the frame's 8 from row 1, which must be
  // one no other stream uses and not 0, where the bus's commands go. As Linux's bus places a lone
  // stream that fits in a column, that is column 7.
  struct Stream {
    uint8_t managerPort = 0, device = 0, peripheralPort = 0;
    uint8_t channels = 0, wordLength = 0;
    uint8_t column = 7;
    bool records = false;
  };
  // Sets the ports up in the bank not in use, beside those of the streams already prepared, and
  // switches to it, then has the peripheral prepare its port, which it says is done with an alert;
  // enable turns the channels on the same way, and disable off in both banks, and unprepares the
  // port. One of these runs at a time.
  base::Async<bool> prepare(const Stream &stream);
  base::Async<bool> enable(const Stream &stream);
  base::Async<bool> disable(const Stream &stream);

  // Prepares every attached peripheral for the clock to stop, with its wake enabled, and stops the
  // clock. The manager's interrupts are then off and the link may be powered down; start brings
  // the bus back with a bus reset.
  base::Async<bool> stopClock();

  // Turns a running manager's interrupts off and resets it, for its link to go down, and forgets a
  // clock stop: start then resets the bus.
  void stop();

private:
  enum class Reply { kAcknowledged, kIgnored, kRefused };
  struct Command {
    uint8_t device;
    bool write;
    uint32_t address;
    uint8_t value;
  };
  enum class Status : uint8_t { kUnattached, kAttached, kAlert, kReserved };
  struct Device {
    Peripheral *peripheral = nullptr;
    uint64_t id = 0;
    uint8_t interrupts = 0;
    bool wakes = false;
    Status status = Status::kUnattached;
    // Attached and set up, whether an alert has been taken since, and the page its page registers
    // hold, if any.
    bool ready = false, alerted = false, paged = false;
    uint32_t page = 0;
    // The data ports that said, through an alert, that they finished preparing.
    uint16_t portsReady = 0;
    uint32_t attachments = 0;
  };

  // Sends the commands, eight to a batch, after the page writes each needs, and reads each reply
  // into `value`, holding the FIFO meanwhile. Any command not acknowledged ends the transfer;
  // whether one was refused or merely ignored is returned. `ssp` marks the last command with a
  // stream synchronization point, and `synchronized` sends it at the links' hardware sync.
  base::Async<Reply> transfer(std::span<Command> commands, bool ssp = false,
                              bool synchronized = false);
  base::Async<Reply> batch(std::span<const uint32_t> words, std::span<Command *const> replies,
                           bool synchronized);
  base::Async<bool> run(std::span<Command> commands);
  base::Async<bool> configurationUpdate();
  base::Async<bool> setWait(size_t offset, uint32_t mask, uint32_t value);
  base::Async<bool> restartClock();
  base::Async<bool> prepareClockStop(bool prepare);
  void syncArm();
  void syncGo();
  void enableInterrupts(bool enable);
  void forget(uint8_t number);
  void warn(const char *what);

  base::Task statusTask();
  base::Task checkAttached(uint64_t start);
  base::Async<bool> updateStatus();
  base::Async<bool> handleStatus(std::array<Status, kDevices + 1> &status);
  base::Async<bool> numberDevices(bool &programmed);
  base::Async<bool> initialize(uint8_t number);
  base::Async<bool> handleAlerts(uint8_t number);
  base::Async<bool> handlePort(uint8_t number, unsigned port);

  base::Async<bool> bankSwitch();
  base::Async<bool> programPorts(const Stream &stream, bool enabled);
  // A stream prepared, and whether its channels are on.
  struct Prepared {
    Stream stream;
    bool enabled = false;
  };
  std::vector<Prepared>::iterator find(const Stream &stream);
  // Programs the bank not in use with every prepared stream as it now stands, and switches to it.
  base::Async<bool> changeBank();

  template <typename T> T read(size_t offset) const {
    return *reinterpret_cast<volatile const T *>(link_ + offset);
  }
  template <typename T> void write(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(link_ + offset) = value;
  }

  base::Executor &executor_;
  volatile uint8_t *link_, *sync_;
  unsigned sublink_;
  uint32_t clock_;
  // Commands go out one transfer at a time; a transfer's batch waits for its replies, which the
  // interrupt takes from the FIFO.
  base::AsyncMutex commands_;
  Events events_;
  std::array<uint32_t, 10> responses_{};
  uint32_t responseCount_ = 0, fifoLevel_ = 0;
  bool replied_ = false;
  // Whether the manager runs with its interrupts on, and whether it stopped its clock. Whether the
  // status task has changes to take, which it is woken for, whether they are to be read from the
  // manager's record of the peripherals' last pings, and whether it is taking them.
  bool running_ = false, clockStopped_ = false;
  bool statusPending_ = false, pingCheck_ = false, handling_ = false;
  base::Waiters statusChanged_;
  uint64_t starts_ = 0;
  std::array<Device, kDevices + 1> devices_{};
  // The bank the bus runs from; the other is the one programmed for a change. A bank holds every
  // port's setup, so each change programs all the prepared streams.
  unsigned bank_ = 0;
  std::vector<Prepared> streams_;
  uint64_t warnedAt_ = 0;
};
} // namespace desktop::intelaudio
