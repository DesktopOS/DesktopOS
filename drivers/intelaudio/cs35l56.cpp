/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cirrus Logic CS35L56 speaker amplifier on SPI
 *   Desktop Drivers
 **********************************************************/
#include "cs35l56.h"

#include <algorithm>
#include <array>
#include <base/log.h>
#include <utility>
#include <vector>

#include "common.h"

// Written from the CS35L56's register layout and the sequences it needs, as Linux's drivers for it
// use them; see drivers/intelaudio/README.md#the-amplifiers.
namespace desktop::intelaudio {
namespace {
constexpr uint32_t kDevId = 0x0, kRevId = 0x4, kOtpId = 0x10;
constexpr uint32_t kAspEnables = 0x4800, kAspControl1 = 0x4804, kAspControl2 = 0x4808;
constexpr uint32_t kAspControl3 = 0x480c, kAspFrame1 = 0x4810, kAspFrame5 = 0x4820;
constexpr uint32_t kAspData1 = 0x4830, kAspData5 = 0x4840, kAspTx1Input = 0x4c20;
constexpr uint32_t kSwireDp3Input = 0x4c70;
constexpr uint32_t kIrqStatus = 0xe004, kIrqEvents4 = 0xe01c, kIrqMask1 = 0xe090,
                   kIrqMask8 = 0xe0ac;
constexpr uint32_t kIrqMask18 = 0xe0d4, kIrqMask20 = 0xe0dc;
constexpr uint32_t kMailboxRaw = 0x11000, kMailbox1 = 0x11020, kMailbox2 = 0x11024;
constexpr uint32_t kRestricted = 0x190f0, kOtpUid = 0x300d4;
// The firmware's registers, as revision B2 places them.
constexpr uint32_t kFirmwareVersion = 0x2800010, kHaloState = 0x2803d20, kPowerState = 0x2804678;
constexpr uint32_t kUserMute = 0x3400024, kUserVolume = 0x340002c, kPosture = 0x3400094;
constexpr uint32_t kProtection = 0x34000d8, kTransducerState = 0x3400150;
constexpr uint32_t kFirmwareMissing = 1, kAlgorithms = 0x2800000;
constexpr uint32_t kPing = 0x0a000000, kPlay = 0x0b000001, kPause = 0x0b000002;
constexpr uint32_t kReinitialize = 0x0b000003, kPreventHibernate = 0x02000003;
constexpr uint32_t kAllowHibernate = 0x02000004;
constexpr uint32_t kShutdown = 0x02000005, kSystemReset = 0x02000007;
constexpr uint32_t kDevIdValue = 0x35a56, kRevisionB2 = 0xb2, kTuningVersion = 0x040509;
// IRQ1_EINT_4's event for the OTP having loaded, after which the registers have their defaults.
constexpr uint32_t kBootDone = 2;
// The transducer's power state once its firmware has gone idle.
constexpr uint32_t kPowerSave3 = 3;
// The algorithms whose controls the driver writes: the calibration's, in YM.
constexpr uint32_t kCalibrationAlgorithm = 0x9f210;
// Reads set the top bit of the address; two bytes of padding follow it.
constexpr uint32_t kReadFlag = 0x80000000;
constexpr size_t kChunk = 4096;
// From the wake transactions to the control port taking commands, and from a reset to it.
constexpr uint64_t kWakeHold = 1000, kPortReady = 2200, kResetToPortReady = 4700;

// The firmware's user volume: quarter decibels, signed in ten bits from bit 6, as Linux's
// MAIN_RENDER_USER_VOLUME control places them.
constexpr int kQuietest = -400;
uint32_t volumeWord(int quarters) { return (static_cast<uint32_t>(quarters) & 0x3ff) << 6; }

void be32(uint8_t *out, uint32_t value) {
  for (int index = 0; index < 4; ++index)
    out[index] = static_cast<uint8_t>(value >> (24 - 8 * index));
}
uint32_t be32(const uint8_t *in) {
  return uint32_t{in[0]} << 24 | uint32_t{in[1]} << 16 | uint32_t{in[2]} << 8 | in[3];
}
} // namespace

base::Async<bool> Cs35l56::write(uint32_t address, uint32_t value) {
  std::array<uint8_t, 10> message{};
  be32(message.data(), address);
  be32(message.data() + 6, value);
  co_return co_await codec_.spi(device_, message);
}

base::Async<bool> Cs35l56::writeBlock(uint32_t address, std::span<const uint8_t> bytes) {
  std::vector<uint8_t> message;
  for (size_t at = 0; at < bytes.size(); at += kChunk) {
    auto part = bytes.subspan(at, std::min(kChunk, bytes.size() - at));
    message.assign(6, 0);
    be32(message.data(), address + static_cast<uint32_t>(at));
    message.insert(message.end(), part.begin(), part.end());
    co_await codec_.spi(device_, message);
  }
  co_return true;
}

base::Async<bool> Cs35l56::readBlock(uint32_t address, std::span<uint8_t> bytes) {
  std::array<uint8_t, 6> command{};
  for (size_t at = 0; at < bytes.size(); at += kChunk) {
    be32(command.data(), (address + static_cast<uint32_t>(at)) | kReadFlag);
    co_await codec_.spi(device_, command, bytes.subspan(at, std::min(kChunk, bytes.size() - at)));
  }
  co_return true;
}

base::Async<uint32_t> Cs35l56::read(uint32_t address) {
  std::array<uint8_t, 4> value{};
  co_await readBlock(address, value);
  co_return be32(value.data());
}

base::Async<bool> Cs35l56::waitFor(uint32_t address, uint32_t mask, uint32_t value, uint64_t poll,
                                   uint64_t timeout, const char *failure) {
  auto deadline = now() + timeout;
  while ((co_await read(address) & mask) != value) {
    require(now() < deadline, failure);
    co_await delay(executor_, poll);
  }
  co_return true;
}

// The firmware takes a command from its mailbox and clears it once done.
base::Async<bool> Cs35l56::mailbox(uint32_t command) {
  co_await write(kMailbox1, command);
  co_return co_await waitFor(kMailbox1, ~0u, 0, 250, 5000, "an amplifier did not take a command");
}

// What Linux's cs35l56_hw_init and cs35l56_init do for an amplifier on SPI: wake it with two
// transactions, wait for its firmware to boot, identify it, read its unique ID, then keep it from
// hibernating and set its registers.
base::Async<bool> Cs35l56::start() {
  (void)co_await read(kIrqStatus);
  co_await delay(executor_, kWakeHold);
  (void)co_await read(kIrqStatus);
  co_await delay(executor_, kPortReady);
  auto revision = co_await read(kRevId) & 0xff;
  if (revision != kRevisionB2) {
    base::logError("The %s amplifier is revision %02x, not B2.", name_.c_str(), revision);
    require(false, "an amplifier is not revision B2");
  }
  co_await waitForFirmware();
  require((co_await read(kDevId) & 0xffffff) == kDevIdValue, "an amplifier is not a CS35L56");
  secured_ = co_await read(kRestricted) & 7;
  auto otp = co_await read(kOtpId);
  protection_ = co_await read(kProtection);
  version_ = co_await read(kFirmwareVersion);
  std::array<uint8_t, 12> uid{};
  co_await readBlock(kOtpUid, uid);
  uid_ = halo::siliconId(uid);
  base::logInfo("The %s amplifier is a CS35L56%s, revision B2, OTP %u, firmware %u.%u.%u%s.",
                name_.c_str(), secured_ ? " (secured)" : "", otp, version_ >> 16,
                (version_ >> 8) & 0xff, version_ & 0xff,
                protection_ & kFirmwareMissing ? " from ROM" : "");
  co_await mailbox(kPreventHibernate);
  hibernating_ = false;
  co_return co_await setRegisters();
}

// The interrupts that default to unmasked masked, and registers the firmware may have changed set
// back to their defaults: SoundWire routing nothing here uses, mute off and the volume set.
base::Async<bool> Cs35l56::setRegisters() {
  co_await write(kIrqMask20, 0xffffffff);
  co_await write(kIrqMask1, co_await read(kIrqMask1) & ~(1u << 31));
  co_await write(kIrqMask8, co_await read(kIrqMask8) & ~(1u << 31));
  const std::array<std::pair<uint32_t, uint32_t>, 8> defaults{{
      {kSwireDp3Input, 0x18},
      {kSwireDp3Input + 4, 0x19},
      {kSwireDp3Input + 8, 0x29},
      {kSwireDp3Input + 12, 0x28},
      {kIrqMask18, 0x1f7df0ff},
      {kUserMute, 0},
      {kUserVolume, volumeWord(volume_)},
      {kPosture, 0},
  }};
  for (auto [address, value] : defaults)
    co_await write(address, value);
  co_return true;
}

// The serial port: its slots 16 bits in 32-bit frames clocked by the codec, both channels
// received, and the amplifier's output answering in its own slot.
base::Async<bool> Cs35l56::setPort() {
  const std::array<std::pair<uint32_t, uint32_t>, 8> port{{
      {kAspControl2, 0x10100244},
      {kAspControl3, 3},
      {kAspControl1, 0x21},
      {kAspFrame1, 0x3f3f0100},
      {kAspFrame5, 0x003f0100},
      {kAspData1, 16},
      {kAspData5, 16},
      {kAspTx1Input + 4 * slot_, 0x32},
  }};
  for (auto [address, value] : port)
    co_await write(address, value);
  co_return true;
}

// The HALO core's state once its ROM or firmware has booted.
base::Async<bool> Cs35l56::waitForFirmware() {
  auto deadline = now() + 250000;
  for (;;) {
    auto state = co_await read(kHaloState);
    if (state >= 2 && state < 0xffff)
      co_return true;
    require(now() < deadline, "an amplifier's firmware did not boot");
    co_await delay(executor_, 1000);
  }
}

// As Linux's cs35l56_runtime_suspend_common: the firmware left to reach power state 3, the OTP's
// boot event cleared so that loading again shows, then hibernation allowed, the last access.
base::Async<bool> Cs35l56::hibernate() {
  if (hibernating_)
    co_return true;
  auto deadline = now() + 300000;
  while (co_await read(kTransducerState) < kPowerSave3) {
    if (now() >= deadline) {
      base::logWarning("The %s amplifier did not go idle before hibernating.", name_.c_str());
      break;
    }
    co_await delay(executor_, 500);
  }
  co_await write(kIrqEvents4, kBootDone);
  co_await write(kMailbox1, kAllowHibernate);
  hibernating_ = true;
  co_return true;
}

// As cs35l56_runtime_resume_common and cs35l56_is_fw_reload_needed: two transactions a wake hold
// apart, which wake it, the firmware's boot awaited, and hibernation prevented. The DSP's memories
// keep the firmware, its tuning and its calibration through hibernation unless power went, which
// the protection register tells; its other registers do not survive it, and the OTP having loaded
// again tells that they need setting.
base::Async<bool> Cs35l56::wake() {
  (void)co_await read(kIrqStatus);
  co_await delay(executor_, kWakeHold);
  (void)co_await read(kIrqStatus);
  co_await delay(executor_, kPortReady);
  co_await waitForFirmware();
  co_await mailbox(kPreventHibernate);
  hibernating_ = false;
  if (co_await read(kProtection) & kFirmwareMissing ||
      co_await read(kFirmwareVersion) != kTuningVersion) {
    base::logInfo("The %s amplifier lost its firmware while it hibernated.", name_.c_str());
    co_return false;
  }
  bool reset = co_await read(kIrqEvents4) & kBootDone;
  if (reset) {
    co_await setRegisters();
    co_await setPort();
  } else {
    // Its registers were kept, and the volume may have changed meanwhile.
    co_await write(kUserVolume, volumeWord(volume_));
  }
  if (!std::exchange(saidKept_, true))
    base::logInfo("The %s amplifier kept its firmware while it hibernated%s.", name_.c_str(),
                  reset ? ", and its registers were set again" : "");
  co_return true;
}

// The reset must have the bus to itself: the codec's controller has only this message in flight.
// MBOX_2 answers once the firmware is back.
base::Async<bool> Cs35l56::systemReset() {
  co_await write(kMailbox1, kSystemReset);
  co_await delay(executor_, kResetToPortReady);
  co_await write(kMailboxRaw, kPing);
  co_await delay(executor_, kResetToPortReady);
  auto deadline = now() + 250000;
  for (;;) {
    auto answer = co_await read(kMailbox2);
    if (answer > 0 && answer < 0xffffffff)
      break;
    require(now() < deadline, "an amplifier did not come back from its reset");
    co_await delay(executor_, 1000);
  }
  co_return true;
}

base::Async<bool> Cs35l56::readAlgorithms(halo::Algorithms &algorithms) {
  std::array<uint8_t, halo::kHeaderBytes> header{};
  co_await readBlock(kAlgorithms, header);
  uint32_t count = 0;
  if (auto refused = halo::parseHeader(header, algorithms, count)) {
    base::logError("The %s amplifier's algorithm list: %s.", name_.c_str(), refused);
    require(false, "an amplifier's algorithm list was refused");
  }
  std::vector<uint8_t> list(count * halo::kAlgorithmBytes + 4);
  co_await readBlock(kAlgorithms + halo::kHeaderBytes, list);
  if (auto refused = halo::parseList(list, count, algorithms)) {
    base::logError("The %s amplifier's algorithm list: %s.", name_.c_str(), refused);
    require(false, "an amplifier's algorithm list was refused");
  }
  co_return true;
}

// As Linux's cs35l56_patch does for an amplifier missing its firmware, and for one already running
// some, so that it always runs these files: the DSP shut down, the firmware and then the tuning
// written into its memories, and a reset into them. Then the calibration, and a reinitialization
// that takes it in.
base::Async<bool> Cs35l56::boot(const halo::Firmware &firmware, std::span<const uint8_t> tuning,
                                std::span<const uint8_t> calibrations) {
  co_await start();
  require(!secured_, "an amplifier is secured, and these files are for unsecured parts");
  halo::Calibration calibration;
  if (auto refused = halo::findCalibration(calibrations, uid_, slot_, calibration)) {
    base::logError("The %s amplifier (%016llx) has no calibration: %s.", name_.c_str(),
                   static_cast<unsigned long long>(uid_), refused);
    require(false, "an amplifier has no calibration");
  }
  auto began = now();
  co_await mailbox(kShutdown);
  co_await waitFor(kPowerState, ~0u, 1, 1000, 250000, "an amplifier's DSP did not shut down");
  for (const auto &each : firmware.writes)
    co_await writeBlock(each.address, each.bytes);
  halo::Algorithms algorithms;
  co_await readAlgorithms(algorithms);
  halo::Tuning tuned;
  if (auto refused = halo::parseTuning(tuning, algorithms, tuned)) {
    base::logError("The %s amplifier's tuning: %s.", name_.c_str(), refused);
    require(false, "an amplifier's tuning was refused");
  }
  require(tuned.version == kTuningVersion, "an amplifier's tuning is for other firmware");
  if (tuned.unplaced)
    base::logWarning("The %s amplifier's tuning has %u blocks for algorithms its firmware lacks.",
                     name_.c_str(), tuned.unplaced);
  for (const auto &each : tuned.writes)
    co_await writeBlock(each.address, each.bytes);
  co_await systemReset();
  co_await start();
  require(version_ == kTuningVersion, "an amplifier did not start the firmware it was given");
  co_await write(kProtection, protection_ & ~kFirmwareMissing);

  // The calibration's controls, each a 24-bit word in YM: the ambient temperature sign-extended,
  // the resistance, the status, and a checksum of the resistance plus one.
  struct Control {
    const char *name;
    uint32_t value;
  };
  const Control controls[] = {
      {"CAL_AMBIENT", static_cast<uint32_t>(int32_t{calibration.ambient})},
      {"CAL_R", calibration.resistance},
      {"CAL_STATUS", calibration.status},
      {"CAL_CHECKSUM", uint32_t{calibration.resistance} + 1u},
  };
  for (auto control : controls) {
    auto at =
        halo::controlAddress(firmware, algorithms, kCalibrationAlgorithm, halo::kYm, control.name);
    require(at, "the firmware lacks a calibration control");
    co_await write(at, control.value);
  }
  co_await mailbox(kReinitialize);
  co_await setPort();
  base::logInfo("The %s amplifier runs its firmware, tuned and calibrated (%.1f s).", name_.c_str(),
                (now() - began) / 1e6);
  co_return true;
}

// Its serial port's two inputs and its own output on, then the firmware told to play, which it
// has done once the transducer reaches power state 0.
base::Async<bool> Cs35l56::play() {
  co_await write(kAspEnables, 0x30000 | (1u << slot_));
  co_await write(kMailbox1, kPlay);
  co_return co_await waitFor(kTransducerState, ~0u, 0, 500, 50000,
                             "an amplifier did not start playing");
}

base::Async<bool> Cs35l56::pause() {
  co_await mailbox(kPause);
  co_return co_await write(kAspEnables, 0);
}

base::Async<bool> Cs35l56::setVolume(int quarters) {
  volume_ = std::clamp(quarters, kQuietest, 0);
  if (hibernating_)
    co_return true;
  co_return co_await write(kUserVolume, volumeWord(volume_));
}
} // namespace desktop::intelaudio
