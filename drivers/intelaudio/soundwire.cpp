/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SoundWire manager on Intel's audio controllers
 *   Desktop Drivers
 **********************************************************/
#include "soundwire.h"

#include <algorithm>
#include <base/log.h>
#include <bit>

// The Cadence manager's registers and its programming follow Linux's cadence_master.c,
// intel_bus_common.c and intel_ace2x.c, and the handling of peripherals its bus.c, stream.c and
// generic_bandwidth_allocation.c, which are under the BSD 3-clause license as well as the GPL. The
// peripheral registers are the SoundWire specification's, as Linux's sdw_registers.h names them.
namespace desktop::intelaudio {
namespace {
// Manager registers, from the link's.
constexpr size_t kManager = 0x100;
constexpr size_t kConfig = kManager + 0x00, kControl = kManager + 0x04;
constexpr size_t kFrameShapeInit = kManager + 0x14, kConfigUpdate = kManager + 0x18;
constexpr size_t kSspCtrl0 = kManager + 0x20, kSspCtrl1 = kManager + 0x28;
constexpr size_t kClkCtrl0 = kManager + 0x30, kClkCtrl1 = kManager + 0x38;
constexpr size_t kStatus = kManager + 0x40, kIntStatus = kManager + 0x44;
constexpr size_t kIntMask = kManager + 0x48, kPeripheralStatus = kManager + 0x50;
constexpr size_t kPeripheralIntStatus0 = kManager + 0x54, kPeripheralIntStatus1 = kManager + 0x58;
constexpr size_t kPeripheralIntMask0 = kManager + 0x5c, kPeripheralIntMask1 = kManager + 0x60;
constexpr size_t kFifoLevel = kManager + 0x78, kFifoStatus = kManager + 0x7c;
constexpr uint32_t kBusRelease = 1u << 6, kConfigUpdateBit = 1;
constexpr uint32_t kCommandReset = 1u << 7, kSoftReset = 1u << 6, kHardwareReset = 1u << 4;
constexpr uint32_t kClockStopClear = 1u << 2;
constexpr uint32_t kActiveBank = 1u << 20, kClockStopped = 1u << 16;
// The manager's interrupts.
constexpr uint32_t kIntIrq = 1u << 31, kIntReserved = 0x7ffe0000 | 0x70;
constexpr uint32_t kIntPeripherals = 0xf000, kIntControlClash = 1u << 10;
constexpr uint32_t kIntDataClash = 1u << 9, kIntParity = 1u << 8, kIntRxWatermark = 1u << 2;
// Each peripheral's four bits of change in PERIPHERAL_INTSTAT, and its two of status, as its pings
// last gave it, in PERIPHERAL_STAT.
constexpr uint64_t kChangedUnattached = 1, kChangedAttached = 2, kChangedAlert = 4;
// A data port's registers, bank 1's 0x18 after bank 0's.
constexpr size_t dpConfig(unsigned port, unsigned bank) {
  return kManager + 0x100 + 0x80 * port + 0x18 * bank;
}
constexpr size_t kDpChannels = 4, kDpSampleCtrl = 8, kDpOffsetCtrl = 0xc, kDpHctrl = 0x10;
constexpr size_t portCtrl(unsigned port) { return kManager + 0x130 + 0x80 * port; }
constexpr size_t pdiConfig(unsigned pdi) { return kManager + 0x1100 + 16 * pdi; }
constexpr uint32_t kPortDirection = 1u << 7, kPortTestFailed = 1u << 1, kPortBulk = 1u << 16;
constexpr uint32_t kPdiSoftReset = 1u << 24;
// The manager's IP registers, and its command FIFO, through which the replies come back too.
constexpr size_t kIp = kManager + 0x4000;
constexpr size_t kIpConfig = kIp + 0x0, kIpControl = kIp + 0x4, kCommands = kIp + 0x80;
constexpr uint32_t kIpMultiManager = 1u << 7, kIpSniffer = 1u << 5, kIpCommandMode = 1u << 3;
constexpr uint32_t kIpOperation = 7, kIpCommandAccept = 1u << 1, kIpBlockWakeup = 1u << 0;
constexpr uint32_t kIpResetDelay = 7u << 8;
constexpr size_t kFifoDepth = 8;
constexpr uint32_t kSspTag = 1u << 31, kRead = 2, kWrite = 3, kAck = 1, kNack = 2;
// The multi-link capability's LSYNC: each sublink's command sync, armed before commands that must
// go out together, and the go that sends them at the next hardware sync.
constexpr uint32_t kCommandSync = 1u << 24, kSyncGo = 1u << 23;

// A frame of 50 rows and 8 columns: index 1 of the specification's row counts, 3 of its column
// counts. At a double-rate clock of 19.2 MHz that is 48000 frames a second, and a stream
// synchronization point every 12, as the links' 4 kHz sync has it.
constexpr uint32_t kFrameShape = 3 | 1 << 3, kSspInterval = 12, kRate = 19200000;
// How long a command's reply and a peripheral's clock stop preparation may take, as Linux's
// CDNS_TX_TIMEOUT and the CS42L43's clock stop timeout have them, and a port's preparation.
constexpr uint64_t kCommandTimeout = 500000, kClockStopTimeout = 300000;
constexpr uint64_t kPrepareTimeout = 50000;
// Linux waits this long after starting the bus to look at the peripherals' pings, for an
// attachment the status interrupt did not report.
constexpr uint64_t kAttachCheck = 100000;
constexpr unsigned kAlertRetries = 10;

// Peripheral registers: the SoundWire control port's (SCP) and each data port's (DPn).
constexpr uint32_t kScpInt1 = 0x40, kScpIntMask1 = 0x41, kScpIntStat2 = 0x42;
constexpr uint32_t kScpIntStat3 = 0x43, kScpControl = 0x44, kScpStatus = 0x44;
constexpr uint32_t kScpSystemControl = 0x45, kScpDevNumber = 0x46, kScpPage1 = 0x48;
constexpr uint32_t kScpPage2 = 0x49, kScpBusClockBase = 0x4d, kScpDevId = 0x50;
constexpr uint32_t kScpFrameCtrl = 0x60, kScpBusClockScale = 0x62;
constexpr uint8_t kScpParity = SoundWire::kParityInterrupt;
constexpr uint8_t kScpBusClash = SoundWire::kBusClashInterrupt;
constexpr uint8_t kScpImplementation = SoundWire::kOwnInterrupt;
constexpr uint8_t kScpPorts0To3 = 0x78, kScpCascade2 = 0x80, kScpPorts4To10 = 0x7f;
constexpr uint8_t kScpCascade3 = 0x80, kScpPorts11To14 = 0x0f;
constexpr uint8_t kClockStopNow = 2, kClockStopNotFinished = 1;
constexpr uint8_t kClockStopPrepare = 1, kWakeUpEnable = 8;
// The bus clock's base, 19.2 MHz, and its scale, 2 for a 9.6 MHz bus, in both banks.
constexpr uint8_t kClockBase19200000 = 1, kClockScale = 2;
constexpr uint32_t dp(unsigned port) { return 0x100 * port; }
constexpr uint32_t kDpIntMask = 1, kDpPortCtrl = 2, kDpBlockCtrl1 = 3, kDpPrepareStatus = 4;
constexpr uint32_t kDpPrepareCtrl = 5, kDpChannelEnable = 0x20, kDpSampleCtrl1 = 0x22;
constexpr uint32_t kDpSampleCtrl2 = 0x23, kDpOffsetCtrl1 = 0x24, kDpOffsetCtrl2 = 0x25;
constexpr uint32_t kDpHCtrl = 0x26, kDpBlockCtrl3 = 0x27, kBankOffset = 0x10;
// A data port's interrupts, and DP0's: test failure, port ready, DP0's BRA failure and its SDCA
// cascade, and the implementation-defined three.
constexpr uint8_t kDpTestFail = 1, kDpPortReady = 2, kDpImplementation = 0xe0;
constexpr uint8_t kDp0BraFailure = 4, kDp0SdcaCascade = 8;
// One sample interval a frame, the samples from row 1 of a stream's column, for as many bits as a
// column holds.
constexpr uint16_t kSampleInterval = 400;
constexpr uint8_t kOffset1 = 1, kOffset2 = 0;
constexpr unsigned kColumnBits = 48;
// The first and the last column a port uses.
constexpr uint8_t columns(const SoundWire::Stream &stream) {
  return static_cast<uint8_t>(stream.column | stream.column << 4);
}
} // namespace

SoundWire::SoundWire(base::Executor &executor, volatile uint8_t *link, volatile uint8_t *sync,
                     unsigned sublink, uint32_t clock)
    : executor_(executor), link_(link), sync_(sync), sublink_(sublink), clock_(clock),
      commands_(executor), events_(executor), statusChanged_(executor) {
  executor_.spawn(statusTask());
}

void SoundWire::add(uint64_t id, uint8_t number, uint8_t interrupts, bool wakes,
                    Peripheral &peripheral) {
  intelaudio::require(number && number <= kDevices,
                      "a SoundWire peripheral number is out of range");
  auto &device = devices_[number];
  device.peripheral = &peripheral;
  device.id = id;
  device.interrupts = interrupts;
  device.wakes = wakes;
}

void SoundWire::warn(const char *what) {
  if (now() - warnedAt_ < 1000000)
    return;
  warnedAt_ = now();
  base::logWarning("SoundWire: %s.", what);
}

void SoundWire::forget(uint8_t number) {
  auto &device = devices_[number];
  device.status = Status::kUnattached;
  device.ready = device.alerted = device.paged = false;
  device.portsReady = 0;
  events_.notify();
}

void SoundWire::syncArm() {
  if (!sync_)
    return;
  auto *lsync = reinterpret_cast<volatile uint32_t *>(sync_);
  *lsync = *lsync | (kCommandSync << sublink_);
}

void SoundWire::syncGo() {
  if (!sync_)
    return;
  auto *lsync = reinterpret_cast<volatile uint32_t *>(sync_);
  *lsync = *lsync | kSyncGo;
}

base::Async<bool> SoundWire::setWait(size_t offset, uint32_t mask, uint32_t value) {
  auto deadline = now() + 10000;
  while ((read<uint32_t>(offset) & mask) != value) {
    if (now() >= deadline)
      co_return false;
    co_await delay(executor_, 50);
  }
  co_return true;
}

// Changes to the manager's configuration take effect through this, which it cannot take with its
// clock stopped.
base::Async<bool> SoundWire::configurationUpdate() {
  if (read<uint32_t>(kStatus) & kClockStopped)
    co_return false;
  write<uint32_t>(kConfigUpdate, kConfigUpdateBit);
  co_return co_await setWait(kConfigUpdate, kConfigUpdateBit, 0);
}

void SoundWire::enableInterrupts(bool enable) {
  uint32_t mask = 0, peripherals0 = 0, peripherals1 = 0;
  if (enable) {
    // Every peripheral's changes, the bus's errors, and the replies to commands.
    mask =
        kIntPeripherals | kIntControlClash | kIntDataClash | kIntParity | kIntRxWatermark | kIntIrq;
    peripherals0 = 0xffffffff;
    peripherals1 = 0xffff;
    write<uint32_t>(kPeripheralIntStatus0, read<uint32_t>(kPeripheralIntStatus0));
    write<uint32_t>(kPeripheralIntStatus1, read<uint32_t>(kPeripheralIntStatus1));
  }
  write<uint32_t>(kPeripheralIntMask0, peripherals0);
  write<uint32_t>(kPeripheralIntMask1, peripherals1);
  write<uint32_t>(kIntMask, mask);
}

base::Async<bool> SoundWire::start() {
  intelaudio::require(clock_ && clock_ * 2 % kRate == 0,
                      "the SoundWire clock is not a multiple of 9.6 MHz");
  if (read<uint32_t>(kStatus) & kClockStopped)
    co_return co_await restartClock();

  // The bus is reset, so every peripheral attaches again.
  running_ = false;
  streams_.clear();
  ++starts_;
  for (uint8_t number = 1; number <= kDevices; ++number)
    forget(number);
  // As intel_start_bus, and after a clock stop whose context the link's power-down took, as
  // intel_start_bus_after_reset: no reset of the manager's own then, but its clock restarted.
  bool afterClockStop = std::exchange(clockStopped_, false);
  if (!afterClockStop) {
    write<uint32_t>(kControl, read<uint32_t>(kControl) | kSoftReset);
    intelaudio::require(co_await configurationUpdate(),
                        "the SoundWire manager did not take its configuration");
    intelaudio::require(co_await setWait(kControl, kSoftReset, 0),
                        "the SoundWire manager did not finish its reset");
  }
  syncArm();
  auto divider = clock_ * 2 / kRate - 1;
  write<uint32_t>(kClkCtrl0, (read<uint32_t>(kClkCtrl0) & ~0xffu) | divider);
  write<uint32_t>(kClkCtrl1, (read<uint32_t>(kClkCtrl1) & ~0xffu) | divider);
  write<uint32_t>(kFrameShapeInit, kFrameShape);
  write<uint32_t>(kSspCtrl0, kSspInterval);
  write<uint32_t>(kSspCtrl1, kSspInterval);
  fifoLevel_ = read<uint32_t>(kFifoLevel);
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kCommandReset);
  write<uint32_t>(kIpControl, (read<uint32_t>(kIpControl) | kIpCommandAccept) & ~kIpBlockWakeup);
  write<uint32_t>(kConfig, read<uint32_t>(kConfig) & ~kBusRelease);
  // Normal operation, commands through the FIFO and no sniffing; one of several managers whose
  // bank switches the links' hardware sync times, where there is one.
  auto ip = read<uint32_t>(kIpConfig) & ~(kIpOperation | kIpCommandMode | kIpSniffer);
  write<uint32_t>(kIpConfig, sync_ ? ip | kIpMultiManager : ip & ~kIpMultiManager);
  if (afterClockStop) {
    write<uint32_t>(kControl, read<uint32_t>(kControl) | kClockStopClear);
    intelaudio::require(co_await setWait(kControl, kClockStopClear, 0) &&
                            co_await setWait(kStatus, kClockStopped, 0),
                        "the SoundWire clock did not restart");
  }
  write<uint32_t>(kConfigUpdate, kConfigUpdateBit);
  syncGo();
  intelaudio::require(co_await setWait(kConfigUpdate, kConfigUpdateBit, 0),
                      "the SoundWire manager did not take its configuration");
  enableInterrupts(true);
  running_ = true;
  // Out of reset with a reset the hardware generates, of the longest length, which resets the bus.
  write<uint32_t>(kIpControl, read<uint32_t>(kIpControl) | kIpResetDelay);
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kHardwareReset);
  intelaudio::require(co_await configurationUpdate(),
                      "the SoundWire manager did not leave its reset");
  bank_ = 0;
  executor_.spawn(checkAttached(starts_));
  co_return true;
}

// As intel_start_bus_after_reset for a manager whose context survived: the clock restarted, and
// the peripherals, still numbered, taken out of their clock stop preparation.
base::Async<bool> SoundWire::restartClock() {
  enableInterrupts(true);
  running_ = true;
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kClockStopClear);
  intelaudio::require(co_await setWait(kControl, kClockStopClear, 0) &&
                          co_await setWait(kStatus, kClockStopped, 0),
                      "the SoundWire clock did not restart");
  write<uint32_t>(kIpControl, (read<uint32_t>(kIpControl) | kIpCommandAccept) & ~kIpBlockWakeup);
  write<uint32_t>(kIpConfig, read<uint32_t>(kIpConfig) & ~kIpOperation);
  intelaudio::require(co_await configurationUpdate(),
                      "the SoundWire manager did not take its configuration");
  clockStopped_ = false;
  co_await prepareClockStop(false);
  executor_.spawn(checkAttached(++starts_));
  co_return true;
}

// Each attached peripheral told to prepare for the clock to stop, with its wake enabled if it
// wakes, or to stop preparing; then a broadcast read of their status until none is still at it.
base::Async<bool> SoundWire::prepareClockStop(bool prepare) {
  bool any = false;
  for (uint8_t number = 1; number <= kDevices; ++number) {
    auto &device = devices_[number];
    if (!device.peripheral || device.status == Status::kUnattached)
      continue;
    any = true;
    Command command{number, true, kScpSystemControl, 0};
    if (prepare) {
      command.value = kClockStopPrepare | (device.wakes ? kWakeUpEnable : 0);
    } else {
      Command current{number, false, kScpSystemControl, 0};
      if (co_await transfer(std::span(&current, 1)) != Reply::kAcknowledged)
        continue;
      command.value = static_cast<uint8_t>(current.value & ~kClockStopPrepare);
    }
    if (co_await transfer(std::span(&command, 1)) == Reply::kRefused)
      warn("a peripheral refused its clock stop preparation");
  }
  if (!any)
    co_return true;
  auto deadline = now() + kClockStopTimeout;
  while (true) {
    Command status{kBroadcast, false, kScpStatus, 0};
    if (co_await transfer(std::span(&status, 1)) != Reply::kAcknowledged ||
        !(status.value & kClockStopNotFinished))
      co_return true;
    if (now() >= deadline) {
      base::logWarning("SoundWire peripherals did not finish %s for the clock to stop.",
                       prepare ? "preparing" : "unpreparing");
      co_return false;
    }
    co_await delay(executor_, 1000);
  }
}

// As sdw_cdns_clock_stop and intel_stop_bus: peripheral changes no longer taken, wakes blocked at
// the manager, the peripherals prepared, the broadcast that stops the clock, and the manager's
// interrupts off. The status task is let finish what it is handling first.
base::Async<bool> SoundWire::stopClock() {
  if (!running_ || (read<uint32_t>(kStatus) & kClockStopped))
    co_return true;
  write<uint32_t>(kIntMask, read<uint32_t>(kIntMask) & ~kIntPeripherals);
  co_await events_.wait(kCommandTimeout, [&] { return !handling_; });
  // Masked again, since the task unmasks them as it finishes.
  write<uint32_t>(kIntMask, read<uint32_t>(kIntMask) & ~kIntPeripherals);
  statusPending_ = pingCheck_ = false;
  write<uint32_t>(kIpControl, read<uint32_t>(kIpControl) | kIpBlockWakeup);
  intelaudio::require(co_await configurationUpdate(),
                      "the SoundWire manager did not take its configuration");
  co_await prepareClockStop(true);
  Command stop{kBroadcast, true, kScpControl, kClockStopNow};
  intelaudio::require(co_await transfer(std::span(&stop, 1)) != Reply::kRefused,
                      "a SoundWire peripheral refused to stop the clock");
  bool stopped = co_await setWait(kStatus, kClockStopped, kClockStopped);
  running_ = false;
  enableInterrupts(false);
  intelaudio::require(stopped, "the SoundWire clock did not stop");
  clockStopped_ = true;
  events_.notify();
  co_return true;
}

void SoundWire::stop() {
  // A manager not running may be on a link already down, whose registers are not touched.
  if (std::exchange(running_, false)) {
    enableInterrupts(false);
    write<uint32_t>(kControl, read<uint32_t>(kControl) | kSoftReset);
    write<uint32_t>(kConfigUpdate, kConfigUpdateBit);
  }
  clockStopped_ = false;
  streams_.clear();
  for (uint8_t number = 1; number <= kDevices; ++number)
    forget(number);
}

void SoundWire::interrupt() {
  if (!running_)
    return;
  auto status = read<uint32_t>(kIntStatus);
  if ((status & kIntReserved) || !(status & kIntIrq))
    return;
  if (status & kIntRxWatermark) {
    // The FIFO may report two replies more than its depth.
    responseCount_ = std::min<uint32_t>(read<uint32_t>(kFifoStatus) & 0x3f, responses_.size());
    for (uint32_t index = 0; index < responseCount_; ++index)
      responses_[index] = read<uint32_t>(kCommands + 4 * index);
    write<uint32_t>(kIntStatus, kIntRxWatermark);
    status &= ~kIntRxWatermark;
    replied_ = true;
    events_.notify();
  }
  if (status & kIntParity)
    warn("the manager saw a parity error");
  if (status & kIntControlClash)
    warn("a peripheral drove the bus during a control word");
  if (status & kIntDataClash)
    warn("peripherals drove the same bit slot");
  if (status & kIntPeripherals) {
    // Masked until the status task has taken the changes.
    write<uint32_t>(kIntMask, read<uint32_t>(kIntMask) & ~kIntPeripherals);
    status &= ~kIntPeripherals;
    statusPending_ = true;
    statusChanged_.notify();
  }
  write<uint32_t>(kIntStatus, status);
}

base::Task SoundWire::checkAttached(uint64_t start) {
  co_await sleep(executor_, kAttachCheck);
  if (!running_ || start != starts_)
    co_return;
  pingCheck_ = statusPending_ = true;
  statusChanged_.notify();
}

base::Task SoundWire::statusTask() {
  while (true) {
    while (!statusPending_)
      co_await statusChanged_;
    statusPending_ = false;
    if (!running_)
      continue;
    handling_ = true;
    try {
      co_await updateStatus();
    } catch (const std::exception &error) {
      base::logWarning("SoundWire: a peripheral's change was not handled: %s.", error.what());
    }
    handling_ = false;
    events_.notify();
    if (running_)
      write<uint32_t>(kIntMask, read<uint32_t>(kIntMask) | kIntPeripherals);
  }
}

// As cdns_update_slave_status_work: the changes taken and cleared, then handled, then, as long as
// a peripheral still pings unnumbered, handled again for it, since a second peripheral attaching
// behind the first changes nothing the manager reports.
base::Async<bool> SoundWire::updateStatus() {
  uint64_t changes = 0;
  if (!std::exchange(pingCheck_, false)) {
    write<uint32_t>(kIntStatus, kIntPeripherals);
    auto low = read<uint32_t>(kPeripheralIntStatus0), high = read<uint32_t>(kPeripheralIntStatus1);
    write<uint32_t>(kPeripheralIntStatus0, low);
    write<uint32_t>(kPeripheralIntStatus1, high);
    changes = uint64_t{high} << 32 | low;
  }
  for (unsigned round = 0;; ++round) {
    // A peripheral that reported exactly one change has it; any other has the status its last
    // ping gave.
    auto pinged = read<uint32_t>(kPeripheralStatus);
    std::array<Status, kDevices + 1> status{};
    for (unsigned number = 0; number <= kDevices; ++number) {
      auto changed = (changes >> (4 * number)) & 0xf;
      if (std::popcount(changed) == 1) {
        status[number] = changed == kChangedUnattached ? Status::kUnattached
                         : changed == kChangedAttached ? Status::kAttached
                         : changed == kChangedAlert    ? Status::kAlert
                                                       : Status::kReserved;
      } else {
        status[number] = static_cast<Status>((pinged >> (2 * number)) & 3);
      }
    }
    co_await handleStatus(status);
    if (!running_ || (read<uint32_t>(kPeripheralStatus) & 3) != 1)
      break;
    if (round == kDevices) {
      warn("a peripheral still pings unnumbered");
      break;
    }
    changes = kChangedAttached;
  }
  co_return true;
}

// As sdw_handle_slave_status: those that fell off the bus first, then an unnumbered one numbered,
// which ends the round, since the one numbered reports attaching under its number; then the rest
// of the numbered ones' changes.
base::Async<bool> SoundWire::handleStatus(std::array<Status, kDevices + 1> &status) {
  for (uint8_t number = 1; number <= kDevices; ++number) {
    auto &device = devices_[number];
    if (device.peripheral && status[number] == Status::kUnattached &&
        device.status != Status::kUnattached)
      forget(number);
  }
  if (status[0] == Status::kAttached) {
    bool programmed = false;
    co_await numberDevices(programmed);
    if (programmed)
      co_return true;
  }
  for (uint8_t number = 1; number <= kDevices; ++number) {
    auto &device = devices_[number];
    if (!device.peripheral)
      continue;
    try {
      switch (status[number]) {
      case Status::kUnattached:
      case Status::kReserved:
        break;
      case Status::kAlert:
        if (device.status != Status::kUnattached)
          co_await handleAlerts(number);
        break;
      case Status::kAttached: {
        auto previous = std::exchange(device.status, Status::kAttached);
        if (previous == Status::kUnattached)
          co_await initialize(number);
        break;
      }
      }
    } catch (const std::exception &error) {
      base::logWarning("SoundWire peripheral %u: %s.", number, error.what());
    }
  }
  co_return true;
}

// As sdw_program_device_num: each unnumbered peripheral reads out its ID and is given its number,
// until none answers. One this driver does not know is left unnumbered.
base::Async<bool> SoundWire::numberDevices(bool &programmed) {
  for (unsigned count = 0; count < 2 * kDevices; ++count) {
    std::array<Command, 6> devid{};
    for (unsigned index = 0; index < devid.size(); ++index)
      devid[index] = {0, false, kScpDevId + index, 0};
    auto reply = co_await transfer(devid);
    if (reply == Reply::kIgnored)
      co_return true;
    intelaudio::require(reply == Reply::kAcknowledged, "a peripheral's ID could not be read");
    uint64_t found = 0;
    for (auto &each : devid)
      found = found << 8 | each.value;
    // The version, in the top nibble, is not compared, as Linux's sdw_compare_devid does not.
    constexpr uint64_t kVersion = 0xfull << 44;
    auto known = std::find_if(devices_.begin() + 1, devices_.end(), [&](const Device &device) {
      return device.peripheral && (device.id & ~kVersion) == (found & ~kVersion);
    });
    if (known == devices_.end()) {
      base::logWarning("SoundWire peripheral %012llx is not one the driver knows; it is left "
                       "unnumbered.",
                       static_cast<unsigned long long>(found));
      co_return true;
    }
    auto number = static_cast<uint8_t>(known - devices_.begin());
    // One not yet seen unattached is left to report that first.
    if (known->status != Status::kUnattached)
      co_return true;
    Command assign{0, true, kScpDevNumber, number};
    intelaudio::require(co_await transfer(std::span(&assign, 1)) == Reply::kAcknowledged,
                        "a peripheral did not take its number");
    known->paged = false;
    if (numbered)
      numbered(number);
    programmed = true;
  }
  co_return true;
}

// As sdw_initialize_slave: the bus clock's base and scale for a peripheral with them, which an
// SDCA class says it has, its control port's interrupts, then the peripheral's own setup. A bus
// clash flagged before the mask was set is cleared, as Intel's managers have Linux do. A parity
// error is left to the first alert, which does not report it: the CS42L43's first is spurious.
base::Async<bool> SoundWire::initialize(uint8_t number) {
  auto &device = devices_[number];
  device.paged = device.alerted = false;
  device.portsReady = 0;
  bool classed = device.id & 0xff;
  if (classed && 19200000 % clock_ == 0) {
    std::array<Command, 3> clocks{{{number, true, kScpBusClockBase, kClockBase19200000},
                                   {number, true, kScpBusClockScale, kClockScale},
                                   {number, true, kScpBusClockScale + kBankOffset, kClockScale}}};
    co_await run(clocks);
  }
  auto flagged = co_await read8(number, kScpInt1);
  if (flagged & kScpBusClash)
    co_await write8(number, kScpInt1, kScpBusClash);
  auto mask = co_await read8(number, kScpIntMask1);
  co_await write8(number, kScpIntMask1, static_cast<uint8_t>(mask | device.interrupts));
  co_await device.peripheral->attached();
  device.ready = true;
  ++device.attachments;
  events_.notify();
  co_return true;
}

// As sdw_handle_slave_alerts: the control port's interrupts read, each handled (the peripheral's
// own passed on, its data ports' taken) and cleared, until none is left.
base::Async<bool> SoundWire::handleAlerts(uint8_t number) {
  auto &device = devices_[number];
  device.status = Status::kAlert;
  bool classed = device.id & 0xff;
  auto int1 = co_await read8(number, kScpInt1);
  auto int2 = co_await read8(number, kScpIntStat2);
  auto int3 = co_await read8(number, kScpIntStat3);
  uint8_t cascade = classed ? (co_await read8(number, dp(0))) & kDp0SdcaCascade : 0;
  for (unsigned count = 0;; ++count) {
    uint8_t clear = 0;
    bool notify = cascade;
    if (int1 & kScpParity) {
      if ((device.interrupts & kScpParity) && device.alerted)
        warn("a peripheral saw a parity error");
      clear |= kScpParity;
    }
    if (int1 & kScpBusClash) {
      if (device.interrupts & kScpBusClash)
        warn("a peripheral saw a bus clash");
      clear |= kScpBusClash;
    }
    if (int1 & kScpImplementation) {
      notify |= (device.interrupts & kScpImplementation) != 0;
      clear |= kScpImplementation;
    }
    unsigned ports = (int1 & kScpPorts0To3) >> 3;
    if (int1 & kScpCascade2)
      ports |= unsigned(int2 & kScpPorts4To10) << 4;
    if (int2 & kScpCascade3)
      ports |= unsigned(int3 & kScpPorts11To14) << 11;
    for (unsigned port = 0; port < 15; ++port)
      if (ports & (1u << port))
        co_await handlePort(number, port);
    if (notify)
      co_await device.peripheral->alert();
    co_await write8(number, kScpInt1, clear);
    device.alerted = true;
    int1 = co_await read8(number, kScpInt1);
    int2 = co_await read8(number, kScpIntStat2);
    int3 = co_await read8(number, kScpIntStat3);
    cascade = classed ? (co_await read8(number, dp(0))) & kDp0SdcaCascade : 0;
    if (!int1 && !int2 && !int3 && !cascade)
      break;
    if (count + 1 == kAlertRetries) {
      warn("a peripheral kept alerting");
      break;
    }
  }
  co_return true;
}

// As sdw_handle_port_interrupt and sdw_handle_dp0_interrupt: a port's readiness noted, its
// interrupts cleared, reserved bits written back as read, until those first seen are gone.
base::Async<bool> SoundWire::handlePort(uint8_t number, unsigned port) {
  uint8_t interrupts = kDpTestFail | kDpPortReady | kDpImplementation;
  if (!port)
    interrupts |= kDp0BraFailure;
  uint8_t kept = port ? 0 : kDp0SdcaCascade;
  auto status = co_await read8(number, dp(port));
  for (unsigned count = 0; count < kAlertRetries && (status & interrupts); ++count) {
    if (status & kDpTestFail)
      warn("a data port failed its test");
    if (status & kDpPortReady) {
      devices_[number].portsReady |= static_cast<uint16_t>(1u << port);
      events_.notify();
    }
    uint8_t clear = static_cast<uint8_t>(status & ~kept);
    co_await write8(number, dp(port), clear);
    status &= co_await read8(number, dp(port));
  }
  co_return true;
}

bool SoundWire::attached(uint8_t number) const {
  return running_ && number <= kDevices && devices_[number].ready;
}

base::Async<bool> SoundWire::waitAttached(uint8_t number, uint64_t patience, uint32_t after) {
  co_return co_await events_.wait(
      patience, [&] { return attached(number) && devices_[number].attachments > after; });
}

base::Async<SoundWire::Reply> SoundWire::batch(std::span<const uint32_t> words,
                                               std::span<Command *const> replies,
                                               bool synchronized) {
  intelaudio::require(running_, "the SoundWire bus is not running");
  auto count = static_cast<uint32_t>(words.size());
  if (fifoLevel_ != count) {
    write<uint32_t>(kFifoLevel, count);
    fifoLevel_ = count;
  }
  replied_ = false;
  if (synchronized)
    syncArm();
  for (size_t index = 0; index < words.size(); ++index)
    write<uint32_t>(kCommands + 4 * index, words[index]);
  if (synchronized)
    syncGo();
  co_await events_.wait(kCommandTimeout, [&] { return replied_ || !running_; });
  if (!replied_) {
    for (auto &device : devices_)
      device.paged = false;
    if (running_) {
      // Whatever came back is drained.
      auto left = std::min<uint32_t>(read<uint32_t>(kFifoStatus) & 0x3f, responses_.size());
      for (uint32_t index = 0; index < left; ++index)
        (void)read<uint32_t>(kCommands + 4 * index);
      write<uint32_t>(kIntStatus, kIntRxWatermark);
    }
    intelaudio::require(false, "a SoundWire command was not answered");
  }
  auto reply = Reply::kAcknowledged;
  for (size_t index = 0; index < words.size(); ++index) {
    auto response = index < responseCount_ ? responses_[index] : 0;
    if (response & kNack)
      reply = Reply::kRefused;
    else if (!(response & kAck))
      reply = reply == Reply::kRefused ? reply : Reply::kIgnored;
    else if (replies[index])
      replies[index]->value = static_cast<uint8_t>(response >> 8);
  }
  co_return reply;
}

base::Async<SoundWire::Reply> SoundWire::transfer(std::span<Command> commands, bool ssp,
                                                  bool synchronized) {
  auto held = co_await commands_.lock();
  std::array<uint32_t, kFifoDepth> words{};
  std::array<Command *, kFifoDepth> replies{};
  for (size_t index = 0; index < commands.size();) {
    size_t queued = 0;
    auto add = [&](uint32_t word, Command *reply) {
      words[queued] = word;
      replies[queued++] = reply;
    };
    while (index < commands.size() && queued < kFifoDepth) {
      auto &command = commands[index];
      intelaudio::require(command.device <= kBroadcast && command.address < 0x80000000,
                          "a SoundWire command is out of range");
      uint32_t address = command.address;
      if (address >= 0x8000) {
        intelaudio::require(command.device && command.device <= kDevices,
                            "a paged SoundWire register was addressed to no one peripheral");
        auto &device = devices_[command.device];
        auto page = address >> 15;
        if (!device.paged || device.page != page) {
          // The page writes go in the batch of the command they serve.
          if (queued + 3 > kFifoDepth)
            break;
          uint32_t to = uint32_t{command.device} << 24 | kWrite << 28;
          add(to | kScpPage1 << 8 | ((address >> 23) & 0xff), nullptr);
          add(to | kScpPage2 << 8 | ((address >> 15) & 0xff), nullptr);
          device.page = page;
          device.paged = true;
        }
        address = (address & 0x7fff) | 0x8000;
      }
      uint32_t word = (command.write ? kWrite : kRead) << 28 | uint32_t{command.device} << 24 |
                      address << 8 | (command.write ? command.value : 0);
      if (ssp && index + 1 == commands.size())
        word |= kSspTag;
      add(word, command.write ? nullptr : &command);
      ++index;
    }
    auto reply = co_await batch(std::span(words).first(queued), std::span(replies).first(queued),
                                synchronized && index == commands.size());
    if (reply != Reply::kAcknowledged) {
      for (auto &device : devices_)
        device.paged = false;
      co_return reply;
    }
  }
  co_return Reply::kAcknowledged;
}

base::Async<bool> SoundWire::run(std::span<Command> commands) {
  auto reply = co_await transfer(commands);
  intelaudio::require(reply != Reply::kRefused, "a SoundWire peripheral refused a command");
  intelaudio::require(reply != Reply::kIgnored,
                      "a SoundWire peripheral did not acknowledge a command");
  co_return true;
}

base::Async<uint8_t> SoundWire::read8(uint8_t device, uint32_t address) {
  Command command{device, false, address, 0};
  co_await run(std::span(&command, 1));
  co_return command.value;
}

base::Async<bool> SoundWire::write8(uint8_t device, uint32_t address, uint8_t value) {
  Command command{device, true, address, value};
  co_return co_await run(std::span(&command, 1));
}

base::Async<uint32_t> SoundWire::read32(uint8_t device, uint32_t address) {
  std::array<Command, 4> bytes{};
  for (unsigned index = 0; index < 4; ++index)
    bytes[index] = {device, false, address + index, 0};
  co_await run(bytes);
  co_return uint32_t{bytes[0].value} | uint32_t{bytes[1].value} << 8 |
      uint32_t{bytes[2].value} << 16 | uint32_t{bytes[3].value} << 24;
}

base::Async<bool> SoundWire::write32(uint8_t device, uint32_t address, uint32_t value) {
  Register one{address, value};
  co_return co_await write32(device, std::span(&one, 1));
}

base::Async<bool> SoundWire::write32(uint8_t device, std::span<const Register> registers) {
  std::vector<Command> commands;
  commands.reserve(registers.size() * 4);
  for (auto each : registers)
    for (unsigned index = 0; index < 4; ++index)
      commands.push_back(
          {device, true, each.address + index, static_cast<uint8_t>(each.value >> (8 * index))});
  co_return co_await run(commands);
}

// Switches the bus to the other bank with a broadcast write of its frame shape, which the
// manager also takes, at the stream synchronization point after the links' next hardware sync,
// as Linux's multi-link bank switch does.
base::Async<bool> SoundWire::bankSwitch() {
  auto next = bank_ ^ 1;
  Command command{kBroadcast, true, kScpFrameCtrl + kBankOffset * next, kFrameShape};
  intelaudio::require(co_await transfer(std::span(&command, 1), true, true) != Reply::kRefused,
                      "a SoundWire peripheral refused the bank switch");
  bank_ = next;
  auto deadline = now() + 5000;
  while (((read<uint32_t>(kStatus) & kActiveBank) != 0) != (next != 0)) {
    if (now() >= deadline) {
      warn("the manager does not report switching banks");
      break;
    }
    co_await delay(executor_, 100);
  }
  co_return true;
}

// The stream's parameters in the bank not in use, on both ends: its word length, sample interval,
// place in the frame, and whether its channels are on.
base::Async<bool> SoundWire::programPorts(const Stream &stream, bool enabled) {
  auto next = bank_ ^ 1;
  auto at = dpConfig(stream.managerPort, next);
  auto config = read<uint32_t>(at);
  // The word length, and normal flow and data modes, with no block grouping or packing.
  config = (config & ~(0x1fu << 8 | 0xfu | 3u << 16 | 1u << 18)) | uint32_t(stream.wordLength - 1)
                                                                       << 8;
  write<uint32_t>(at, config);
  write<uint32_t>(at + kDpSampleCtrl, kSampleInterval - 1);
  write<uint32_t>(at + kDpOffsetCtrl, kOffset1 | kOffset2 << 8);
  write<uint32_t>(at + kDpHctrl, columns(stream));
  write<uint32_t>(at + kDpChannels, enabled ? stream.channels : 0);

  auto port = dp(stream.peripheralPort);
  auto bank = port + kBankOffset * next;
  auto control = co_await read8(stream.device, port + kDpPortCtrl);
  std::array<Command, 9> commands{{
      {stream.device, true, port + kDpPortCtrl, static_cast<uint8_t>(control & ~0xf)},
      {stream.device, true, port + kDpBlockCtrl1, static_cast<uint8_t>(stream.wordLength - 1)},
      {stream.device, true, bank + kDpSampleCtrl1, (kSampleInterval - 1) & 0xff},
      {stream.device, true, bank + kDpOffsetCtrl1, kOffset1},
      {stream.device, true, bank + kDpOffsetCtrl2, kOffset2},
      {stream.device, true, bank + kDpBlockCtrl3, 0},
      {stream.device, true, bank + kDpSampleCtrl2, (kSampleInterval - 1) >> 8},
      {stream.device, true, bank + kDpHCtrl, columns(stream)},
      {stream.device, true, bank + kDpChannelEnable,
       static_cast<uint8_t>(enabled ? stream.channels : 0)},
  }};
  co_return co_await run(commands);
}

std::vector<SoundWire::Prepared>::iterator SoundWire::find(const Stream &stream) {
  return std::ranges::find(streams_, stream.managerPort,
                           [](const Prepared &each) { return each.stream.managerPort; });
}

base::Async<bool> SoundWire::changeBank() {
  // A copy, since stop may forget the streams meanwhile.
  for (const auto &each : std::vector(streams_))
    co_await programPorts(each.stream, each.enabled);
  co_return co_await bankSwitch();
}

base::Async<bool> SoundWire::prepare(const Stream &stream) {
  intelaudio::require(stream.wordLength * std::popcount(unsigned{stream.channels}) <= kColumnBits,
                      "a SoundWire stream does not fit in one column");
  if (find(stream) == streams_.end())
    streams_.push_back({stream});
  // The manager's port sends or receives, and the PDI between it and the controller's stream is the
  // port's own, with the stream's channels.
  auto control = read<uint32_t>(portCtrl(stream.managerPort));
  write<uint32_t>(portCtrl(stream.managerPort),
                  (control & ~(kPortDirection | kPortTestFailed | kPortBulk)) |
                      (stream.records ? kPortDirection : 0));
  write<uint32_t>(pdiConfig(stream.managerPort),
                  kPdiSoftReset | uint32_t{stream.channels} << 8 | stream.managerPort);
  co_await changeBank();
  // As sdw_prep_deprep_slave_ports for a port with the full channel prepare state machine: its
  // port ready interrupt on, then the prepare. It says it is ready with an alert, and its status
  // is read afterwards in any case, as Linux polls it.
  auto port = dp(stream.peripheralPort);
  auto &device = devices_[stream.device];
  auto ready = static_cast<uint16_t>(1u << stream.peripheralPort);
  auto mask = co_await read8(stream.device, port + kDpIntMask);
  co_await write8(stream.device, port + kDpIntMask, static_cast<uint8_t>(mask | kDpPortReady));
  device.portsReady &= static_cast<uint16_t>(~ready);
  co_await write8(stream.device, port + kDpPrepareCtrl, stream.channels);
  co_await events_.wait(kPrepareTimeout, [&] { return (device.portsReady & ready) || !running_; });
  auto deadline = now() + kPrepareTimeout;
  while (co_await read8(stream.device, port + kDpPrepareStatus) & stream.channels) {
    intelaudio::require(now() < deadline, "a SoundWire peripheral did not prepare its port");
    co_await delay(executor_, 1000);
  }
  co_return true;
}

base::Async<bool> SoundWire::enable(const Stream &stream) {
  auto prepared = find(stream);
  intelaudio::require(prepared != streams_.end(), "a SoundWire stream was not prepared");
  prepared->enabled = true;
  co_return co_await changeBank();
}

base::Async<bool> SoundWire::disable(const Stream &stream) {
  auto prepared = find(stream);
  if (prepared == streams_.end())
    co_return true;
  prepared->enabled = false;
  co_await changeBank();
  std::erase_if(streams_, [&](const Prepared &each) {
    return each.stream.managerPort == stream.managerPort;
  });
  // The bank left behind still has the channels on; a later bank switch must not find them so.
  co_await programPorts(stream, false);
  co_await write8(stream.device, dp(stream.peripheralPort) + kDpPrepareCtrl, 0);
  co_return true;
}
} // namespace desktop::intelaudio
