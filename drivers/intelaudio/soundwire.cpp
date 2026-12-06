/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SoundWire manager on Intel's audio controllers
 *   Desktop Drivers
 **********************************************************/
#include "soundwire.h"

#include <base/log.h>

#include "common.h"

// The Cadence manager's registers and its programming follow Linux's cadence_master.c and
// intel_bus_common.c, which are under the BSD 3-clause license as well as the GPL; the peripheral
// registers are the SoundWire specification's, as Linux's sdw_registers.h names them.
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
constexpr size_t kFifoLevel = kManager + 0x78, kFifoStatus = kManager + 0x7c;
constexpr uint32_t kBusRelease = 1u << 6;
constexpr uint32_t kCommandReset = 1u << 7, kSoftReset = 1u << 6, kHardwareReset = 1u << 4;
constexpr uint32_t kActiveBank = 1u << 20, kRxWatermark = 1u << 2;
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
constexpr size_t kFifoDepth = 8;
constexpr uint32_t kSspTag = 1u << 31, kRead = 2, kWrite = 3, kAck = 1, kNack = 2;

// A frame of 50 rows and 8 columns: index 1 of the specification's row counts, 3 of its column
// counts. At a double-rate clock of 19.2 MHz that is 48000 frames a second, about 21 us each, and
// a stream synchronization point every 12, as 4 kHz has it.
constexpr uint32_t kFrameShape = 3 | 1 << 3, kSspInterval = 12, kRate = 19200000;
constexpr uint64_t kFrameMicroseconds = 21;
// Peripheral registers: the SoundWire control port's (SCP) and each data port's (DPn).
constexpr uint32_t kScpDevNumber = 0x46, kScpPage1 = 0x48, kScpPage2 = 0x49;
constexpr uint32_t kScpDevId = 0x50, kScpFrameCtrl = 0x60;
constexpr uint32_t dp(unsigned port) { return 0x100 * port; }
constexpr uint32_t kDpIntMask = 1, kDpPortCtrl = 2, kDpBlockCtrl1 = 3, kDpPrepareStatus = 4;
constexpr uint32_t kDpPrepareCtrl = 5, kDpChannelEnable = 0x20, kDpSampleCtrl1 = 0x22;
constexpr uint32_t kDpSampleCtrl2 = 0x23, kDpOffsetCtrl1 = 0x24, kDpOffsetCtrl2 = 0x25;
constexpr uint32_t kDpHCtrl = 0x26, kDpBlockCtrl3 = 0x27, kBankOffset = 0x10;
constexpr uint8_t kPortReady = 1u << 1;
// One sample interval a frame, the samples from row 1 in column 7, one column wide: a lone stream
// as Linux's bus allocates it in a frame of 8 columns.
constexpr uint16_t kSampleInterval = 400;
constexpr uint8_t kOffset1 = 1, kOffset2 = 0, kHStart = 7, kHStop = 7;
} // namespace

SoundWire::SoundWire(base::Executor &executor, volatile uint8_t *link, uint32_t clock)
    : executor_(executor), link_(link), clock_(clock) {}

base::Async<bool> SoundWire::updateConfiguration() {
  write<uint32_t>(kConfigUpdate, 1);
  auto deadline = now() + 10000;
  while (read<uint32_t>(kConfigUpdate) & 1) {
    require(now() < deadline, "the SoundWire manager did not take its configuration");
    co_await delay(executor_, 50);
  }
  co_return true;
}

base::Async<bool> SoundWire::start() {
  require(clock_ && clock_ * 2 % kRate == 0, "the SoundWire clock is not a multiple of 9.6 MHz");
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kSoftReset);
  co_await updateConfiguration();
  auto deadline = now() + 10000;
  while (read<uint32_t>(kControl) & kSoftReset) {
    require(now() < deadline, "the SoundWire manager did not finish its reset");
    co_await delay(executor_, 50);
  }

  auto divider = clock_ * 2 / kRate - 1;
  write<uint32_t>(kClkCtrl0, (read<uint32_t>(kClkCtrl0) & ~0xffu) | divider);
  write<uint32_t>(kClkCtrl1, (read<uint32_t>(kClkCtrl1) & ~0xffu) | divider);
  write<uint32_t>(kFrameShapeInit, kFrameShape);
  write<uint32_t>(kSspCtrl0, kSspInterval);
  write<uint32_t>(kSspCtrl1, kSspInterval);
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kCommandReset);
  write<uint32_t>(kIpControl, (read<uint32_t>(kIpControl) | kIpCommandAccept) & ~kIpBlockWakeup);
  write<uint32_t>(kConfig, read<uint32_t>(kConfig) & ~kBusRelease);
  // Normal operation, commands through the FIFO, no sniffing, and the only manager on its bus.
  write<uint32_t>(kIpConfig, read<uint32_t>(kIpConfig) &
                                 ~(kIpOperation | kIpCommandMode | kIpSniffer | kIpMultiManager));
  co_await updateConfiguration();
  // Everything is polled.
  write<uint32_t>(kIntMask, 0);
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kHardwareReset);
  co_await updateConfiguration();
  bank_ = 0;
  paged_ = {};
  co_return true;
}

void SoundWire::stop() {
  write<uint32_t>(kIntMask, 0);
  write<uint32_t>(kControl, read<uint32_t>(kControl) | kSoftReset);
  write<uint32_t>(kConfigUpdate, 1);
  paged_ = {};
}

bool SoundWire::attached(uint8_t number) const {
  return ((read<uint32_t>(kPeripheralStatus) >> (2 * number)) & 3) == 1;
}

base::Async<bool> SoundWire::waitAttached(uint8_t number, bool wanted, uint64_t patience) {
  auto deadline = now() + patience;
  while (attached(number) != wanted) {
    if (now() >= deadline)
      co_return false;
    co_await delay(executor_, 1000);
  }
  if (!wanted)
    paged_[number] = false;
  co_return true;
}

base::Async<bool> SoundWire::enumerate(uint64_t id, uint8_t number, uint64_t patience) {
  require(number && number < kBroadcast, "a SoundWire peripheral number is out of range");
  if (!co_await waitAttached(0, true, patience))
    co_return false;
  std::array<Command, 6> devid{};
  for (unsigned index = 0; index < devid.size(); ++index)
    devid[index] = {0, false, kScpDevId + index, 0};
  co_await transfer(devid);
  uint64_t found = 0;
  for (auto &each : devid)
    found = found << 8 | each.value;
  // The version, in the top nibble, is not compared, as Linux's sdw_compare_devid does not.
  constexpr uint64_t kVersion = 0xf0ull << 40;
  if ((found & ~kVersion) != (id & ~kVersion)) {
    base::logError("SoundWire found peripheral %012llx, not %012llx.",
                   static_cast<unsigned long long>(found), static_cast<unsigned long long>(id));
    co_return false;
  }
  co_await write8(0, kScpDevNumber, number);
  paged_[number] = false;
  co_return co_await waitAttached(number, true, 100000);
}

base::Async<bool> SoundWire::batch(std::span<const uint32_t> words,
                                   std::span<Command *const> replies) {
  auto count = static_cast<uint32_t>(words.size());
  write<uint32_t>(kFifoLevel, count);
  for (size_t index = 0; index < words.size(); ++index)
    write<uint32_t>(kCommands + 4 * index, words[index]);
  // One command goes out a frame; the reply to the last is in the frame after.
  co_await delay(executor_, (count + 1) * kFrameMicroseconds);
  auto deadline = now() + 50000;
  while ((read<uint32_t>(kFifoStatus) & 0x3f) < count) {
    if (now() >= deadline) {
      paged_ = {};
      require(false, "a SoundWire command was not answered");
    }
    co_await delay(executor_, 2 * kFrameMicroseconds);
  }
  bool refused = false;
  for (size_t index = 0; index < words.size(); ++index) {
    auto reply = read<uint32_t>(kCommands + 4 * index);
    auto word = words[index];
    bool broadcastWrite = ((word >> 24) & 0xf) == kBroadcast && ((word >> 28) & 7) == kWrite;
    if ((reply & kNack) || (!(reply & kAck) && !broadcastWrite))
      refused = true;
    else if (replies[index])
      replies[index]->value = static_cast<uint8_t>(reply >> 8);
  }
  write<uint32_t>(kIntStatus, kRxWatermark);
  if (refused) {
    paged_ = {};
    require(false, "a SoundWire peripheral did not acknowledge a command");
  }
  co_return true;
}

base::Async<bool> SoundWire::transfer(std::span<Command> commands, bool ssp) {
  std::array<uint32_t, kFifoDepth> words{};
  std::array<Command *, kFifoDepth> replies{};
  size_t queued = 0;
  auto add = [&](uint32_t word, Command *reply) {
    words[queued] = word;
    replies[queued++] = reply;
  };
  for (size_t index = 0; index < commands.size(); ++index) {
    auto &command = commands[index];
    require(command.device <= kBroadcast && command.address < 0x80000000,
            "a SoundWire command is out of range");
    uint32_t address = command.address;
    if (address >= 0x8000) {
      require(command.device && command.device != kBroadcast,
              "a paged SoundWire register was addressed to no one peripheral");
      auto page = address >> 15;
      if (!paged_[command.device] || page_[command.device] != page) {
        if (queued + 3 > kFifoDepth) {
          co_await batch(std::span(words).first(queued), std::span(replies).first(queued));
          queued = 0;
        }
        uint32_t to = uint32_t{command.device} << 24 | kWrite << 28;
        add(to | kScpPage1 << 8 | ((address >> 23) & 0xff), nullptr);
        add(to | kScpPage2 << 8 | ((address >> 15) & 0xff), nullptr);
        page_[command.device] = page;
        paged_[command.device] = true;
      }
      address = (address & 0x7fff) | 0x8000;
    }
    if (queued == kFifoDepth) {
      co_await batch(std::span(words).first(queued), std::span(replies).first(queued));
      queued = 0;
    }
    uint32_t word = (command.write ? kWrite : kRead) << 28 | uint32_t{command.device} << 24 |
                    address << 8 | (command.write ? command.value : 0);
    if (ssp && index + 1 == commands.size())
      word |= kSspTag;
    add(word, command.write ? nullptr : &command);
  }
  if (queued)
    co_await batch(std::span(words).first(queued), std::span(replies).first(queued));
  co_return true;
}

base::Async<uint8_t> SoundWire::read8(uint8_t device, uint32_t address) {
  Command command{device, false, address, 0};
  co_await transfer(std::span(&command, 1));
  co_return command.value;
}

base::Async<bool> SoundWire::write8(uint8_t device, uint32_t address, uint8_t value) {
  Command command{device, true, address, value};
  co_return co_await transfer(std::span(&command, 1));
}

base::Async<uint32_t> SoundWire::read32(uint8_t device, uint32_t address) {
  std::array<Command, 4> bytes{};
  for (unsigned index = 0; index < 4; ++index)
    bytes[index] = {device, false, address + index, 0};
  co_await transfer(bytes);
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
  co_return co_await transfer(commands);
}

// Switches the bus to the other bank with a broadcast write of its frame shape, which the
// manager also takes, at the next stream synchronization point.
base::Async<bool> SoundWire::bankSwitch() {
  auto next = bank_ ^ 1;
  Command command{kBroadcast, true, kScpFrameCtrl + kBankOffset * next, kFrameShape};
  co_await transfer(std::span(&command, 1), true);
  bank_ = next;
  auto deadline = now() + 5000;
  while (((read<uint32_t>(kStatus) & kActiveBank) != 0) != (next != 0)) {
    if (now() >= deadline) {
      if (!bankWarned_)
        base::logWarning("The SoundWire manager does not report switching to bank %u.", next);
      bankWarned_ = true;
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
  write<uint32_t>(at + kDpHctrl, kHStop | kHStart << 4);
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
      {stream.device, true, bank + kDpHCtrl, kHStop | kHStart << 4},
      {stream.device, true, bank + kDpChannelEnable,
       static_cast<uint8_t>(enabled ? stream.channels : 0)},
  }};
  co_return co_await transfer(commands);
}

base::Async<bool> SoundWire::prepare(const Stream &stream) {
  // The manager's port sends, and the PDI the controller's stream feeds it through is the port's
  // own, taking the stream's channels.
  auto control = read<uint32_t>(portCtrl(stream.managerPort));
  write<uint32_t>(portCtrl(stream.managerPort),
                  control & ~(kPortDirection | kPortTestFailed | kPortBulk));
  write<uint32_t>(pdiConfig(stream.managerPort),
                  kPdiSoftReset | uint32_t{stream.channels} << 8 | stream.managerPort);
  co_await programPorts(stream, false);
  co_await bankSwitch();
  // The peripheral says through its port's interrupt status when the port is ready; that is
  // polled, but its mask must allow it.
  auto port = dp(stream.peripheralPort);
  co_await write8(stream.device, port + kDpIntMask, kPortReady);
  co_await write8(stream.device, port + kDpPrepareCtrl, stream.channels);
  auto deadline = now() + 50000;
  while (co_await read8(stream.device, port + kDpPrepareStatus) & stream.channels) {
    require(now() < deadline, "a SoundWire peripheral did not prepare its port");
    co_await delay(executor_, 500);
  }
  co_return true;
}

base::Async<bool> SoundWire::enable(const Stream &stream) {
  co_await programPorts(stream, true);
  co_return co_await bankSwitch();
}

base::Async<bool> SoundWire::disable(const Stream &stream) {
  co_await programPorts(stream, false);
  co_await bankSwitch();
  // The bank left behind still has the channels on; a later bank switch must not find them so.
  co_await programPorts(stream, false);
  auto port = dp(stream.peripheralPort);
  co_await write8(stream.device, port + kDpPrepareCtrl, 0);
  co_await write8(stream.device, port + kDpIntMask, 0);
  co_return true;
}
} // namespace desktop::intelaudio
