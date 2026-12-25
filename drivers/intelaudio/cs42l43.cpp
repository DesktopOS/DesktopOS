/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cirrus Logic CS42L43 codec on SoundWire
 *   Desktop Drivers
 **********************************************************/
#include "cs42l43.h"

#include <array>
#include <base/log.h>
#include <utility>
#include <vector>

#include "common.h"

// Written from the CS42L43's register layout and the sequences it needs, as Linux's drivers for it
// use them; see drivers/intelaudio/README.md#the-codec.
namespace desktop::intelaudio {
namespace {
// Identification and reset.
constexpr uint32_t kDevId = 0x3000, kRevId = 0x3004, kRelId = 0x300c, kSoftReset = 0x3020;
constexpr uint32_t kDevIdValue = 0x042a43, kSoftResetValue = 0x5a000000;
// Clocks.
constexpr uint32_t kMclkSource = 0x7004, kBlockClockControl = 0x7010, kPllControl = 0x7034;
constexpr uint32_t kSampleRate1 = 0x7014, kAspClockConfig1 = 0x7058, kAspClockConfig2 = 0x705c;
constexpr uint32_t kOscillatorDivider = 0x7068, kPllCtrl = 0x14000, kPllFraction = 0x14004;
constexpr uint32_t kPllCalibrationRatio = 0x14008;
constexpr uint32_t kPllSourceSoundWire = 1, kPllReferenceDivide = 2 << 1, kPllReferenceOn = 1 << 3;
constexpr uint32_t kPllEnable = 1, kPllBypass1029 = 1 << 1;
// GPIOs: GPIO 1 drives the left amplifier's chip select, low to select it.
constexpr uint32_t kGpioCtrl1 = 0x6034, kGpioFunction = 0x6040;
constexpr uint32_t kGpioIdle = 0x706, kGpio1Level = 1 << 8;
// The audio serial port, to the amplifiers.
constexpr uint32_t kAspCtrl = 0xa000, kAspFsync1 = 0xa004, kAspDataCtrl = 0xa018;
constexpr uint32_t kAspRxEnable = 0xa020, kAspTxEnable = 0xa024, kAspRxChannel1 = 0xa028;
constexpr uint32_t kAspTxChannel1 = 0xa068;
// The mixer and its inputs, and the codec's speaker amplifiers.
constexpr uint32_t kAspTx1Input = 0xc200, kAspTx2Input = 0xc210, kAmp1Input = 0xc620;
constexpr uint32_t kAmp2Input = 0xc630, kAmpVolume1 = 0x9008, kAmpVolume2 = 0x900c;
constexpr uint32_t kAmpVolumeRamp = 0x9010, kBlockEnable2 = 0x10104, kBlockEnable6 = 0x10114;
// The digital microphones: their clocks' divider and polarity, the high-pass filter and the volume
// of the two decimators that take the second pair of them, the inputs of data port 1's two
// channels, and the pair's enables.
constexpr uint32_t kPdmControl = 0x704c, kDecimatorFilter3 = 0x8044, kDecimatorFilter4 = 0x8048;
constexpr uint32_t kMicrophonePolarity = 0x804c, kDecimatorVolume34 = 0x8054;
constexpr uint32_t kPort1Input1 = 0xc280, kPort1Input2 = 0xc290, kDecimator3 = 0x12;
constexpr uint32_t kDecimator4 = 0x13, kBlockEnable3 = 0x10108, kSecondPair = 3 << 4;
// Each decimator's volume in half decibels, 0x80 being 0 dB, at bit 6 of its half of the register,
// between how fast it falls, at bit 3, and how fast it rises, at bit 0; and its mute at bit 15.
// The volume is 31.5 dB, the highest there is and what Linux recorded with on the XPS 13: a digital
// microphone is far below full scale at the loudness of speech.
constexpr uint32_t bothDecimators(uint32_t half) { return half << 16 | half; }
constexpr uint32_t kMicrophoneVolume = bothDecimators(0xbf << 6 | 2 << 3 | 2);
constexpr uint32_t kMicrophoneFall = bothDecimators(7 << 3),
                   kMicrophoneMute = bothDecimators(1 << 15);
constexpr uint32_t kBlockEnable10 = 0x10124;
// Interrupt status, in 16 INT registers from 0x1b000, each clearing as it is read, and their
// masks, 1 masking, 0xa0 after them. A SHADOW register 0x300 after its INT reads the same bits
// without clearing them. The codec raises its own interrupt to the bus while an unmasked one is
// raised, and it stays raised, cleared or not, until each is.
constexpr uint32_t kInterrupts = 0x1b000, kInterruptMasks = 0x1b0a0;
constexpr size_t kInterruptRegisters = 16;
constexpr uint32_t kGeneralInterrupt = 0xc0, kGeneralInterruptMask = 0xc1;
constexpr uint32_t kPllInt = 0x1b00c, kPllReady = 1, kPllLostLock = 1 << 1;
constexpr uint32_t kSoftInt = 0x1b010, kSoftIntShadow = 0x1b310, kControlApplied = 1 << 4;
// The speaker amplifiers', a bit for each of the two: short circuits, heat, startup and shutdown
// done, supply faults, and faults from the clock stopping under them.
constexpr uint32_t kAmpInt = 0x1b030, kAmpShortCircuit = 3, kAmpHot = 3 << 2;
constexpr uint32_t kAmpOverheated = 3 << 4, kAmpsStarted = 3 << 6, kAmpsShutDown = 3 << 8;
constexpr uint32_t kAmpSupplyFault = 3 << 10, kAmpClockFault = 3 << 12, kAmpInterrupts = 0x3fff;
// The MCU, which the host takes the codec over from.
constexpr uint32_t kMcuInterrupt = 0x10094, kBootControl = 0x101000, kMcuRevision = 0x114000;
constexpr uint32_t kNeedConfigs = 0x11400c, kBootStatus = 0x11401c;
constexpr uint32_t kShadowNeedConfigs = 0x11f8f8, kMissionSelection = 0x11fe0c;
constexpr uint32_t kMissionMcuConfig = 0x11fe10, kMcuDisableValue = 0xf05aa50f;
constexpr uint32_t kControlIndication = 1 << 2, kHardwareLocked = 1 << 1;
// The SPI controller.
constexpr uint32_t kSpiClock = 0x16004, kSpiConfig1 = 0x16010, kSpiConfig2 = 0x16014;
constexpr uint32_t kSpiConfig3 = 0x16018, kSpiConfig4 = 0x16024, kSpiStall = 1 << 16;
constexpr uint32_t kTransfer1 = 0x16200, kTransfer3 = 0x16208, kTransfer4 = 0x1620c;
constexpr uint32_t kTransfer5 = 0x16220, kTransfer6 = 0x16224, kTransfer7 = 0x16228;
constexpr uint32_t kTransfer8 = 0x1622c, kTransferStatus = 0x16300, kTxData = 0x16400;
constexpr uint32_t kRxData = 0x16600, kTxReady = 1, kRxReady = 1 << 4;
constexpr size_t kSpiFifo = 16;
// 49.152 MHz divided by 6: the fastest within the amplifiers' 11 MHz.
constexpr uint32_t kSpiDivider = 3;
// How long the codec may take to attach once the bus starts, and after resetting itself.
constexpr uint64_t kAttachPatience = 1000000, kResetPatience = 5000000;

// Register writes Cirrus Logic gives for revision A parts, as Linux's cs42l43_reva_patch has them.
constexpr SoundWire::Register kRevisionPatch[] = {
    {0x4000, 0x55},
    {0x4000, 0xaa},
    {0x10084, 0},
    {0x1741c, 0x00cd2000},
    {0x1718c, 3},
    {0x4000, 0},
    {kBlockClockControl, 2},
    {0x1700c, 0x011b011b},
    {kOscillatorDivider, 1},
    {0x17004, 5},
    {0x110b0, 0x80790079},
    {kRelId, 0xf},
};

// The speaker path, as the XPS 13's firmware and Linux leave it: 48 kHz throughout; the ASP
// clocked by the codec, 16-bit slots of two channels; the bus's data port 6 channels into
// the ASP's two outputs, and the codec's two amplifiers playing the ASP's two inputs, which the
// amplifiers send back, at 0 dB, the limit Linux's sof_sdw keeps them to.
constexpr SoundWire::Register kSpeakerPath[] = {
    {kSampleRate1, 3},
    {kSampleRate1 + 4, 3},
    {kSampleRate1 + 8, 3},
    {kSampleRate1 + 12, 3},
    {kAspClockConfig1, 0x00010008},
    {kAspClockConfig2, 2},
    {kAspFsync1, 0x40},
    {kAspFsync1 + 4, 1},
    {kAspFsync1 + 8, 3},
    {kAspFsync1 + 12, 0x80},
    {kAspDataCtrl, 0x32},
    {kAspRxChannel1, 0x000f0000},
    {kAspRxChannel1 + 4, 0x000f0001},
    {kAspTxChannel1, 0x000f0000},
    {kAspTxChannel1 + 4, 0x000f0001},
    {kAspTx1Input, 0x2a},
    {kAspTx2Input, 0x2b},
    {kAmp1Input, 0x800020},
    {kAmp2Input, 0x800021},
    {kAmpVolume1, 0x80},
    {kAmpVolume2, 0x80},
    {kAmpVolumeRamp, 0x22},
    {kGpioCtrl1, kGpioIdle},
    {kGpioFunction, 5},
};

// The microphones' path, as Linux leaves it on the XPS 13: the second pair of digital microphones
// through decimators 3 and 4, with their high-pass filters on, to the two channels of data port 1.
constexpr SoundWire::Register kMicrophonePath[] = {
    {kPdmControl, 0},
    {kMicrophonePolarity, 0},
    {kDecimatorFilter3, 1},
    {kDecimatorFilter4, 1},
    {kDecimatorVolume34, kMicrophoneVolume | kMicrophoneMute},
    {kPort1Input1, kDecimator3},
    {kPort1Input2, kDecimator4},
};
} // namespace

Cs42l43::Cs42l43(base::Executor &executor, SoundWire &bus, uint8_t number, uint64_t id)
    : executor_(executor), bus_(bus), number_(number), events_(executor) {
  // Parity errors and bus clashes reported, and its own interrupts, as Linux's driver has them.
  bus.add(id, number,
          SoundWire::kParityInterrupt | SoundWire::kBusClashInterrupt | SoundWire::kOwnInterrupt,
          true, *this);
}

// As Linux's drivers do as the codec attaches: its own interrupt to the bus enabled, and its
// oscillator divider on, which it needs before any read. Then whether it reset since it was set
// up, which clears the release ID the revision patch sets.
base::Async<bool> Cs42l43::attached() {
  co_await bus_.write8(number_, kGeneralInterruptMask, 1);
  co_await write(kOscillatorDivider, 1);
  if (!(co_await read(kRelId)))
    ready_ = false;
  co_return true;
}

// The interrupts' registers read, which clears them, then the codec's own interrupt to the bus.
base::Async<bool> Cs42l43::alert() {
  co_await takeInterrupts();
  (void)co_await bus_.read8(number_, kGeneralInterrupt);
  co_await bus_.write8(number_, kGeneralInterrupt, 1);
  co_return true;
}

// The unmasked interrupts taken for the waits, and the faults reported.
base::Async<bool> Cs42l43::takeInterrupts() {
  auto pll = co_await read(kPllInt);
  auto amp = co_await read(kAmpInt);
  pllRaised_ |= pll;
  ampRaised_ |= amp;
  if (pll & kPllLostLock)
    base::logWarning("The CS42L43's PLL lost its lock.");
  if (amp & kAmpOverheated)
    base::logWarning("A CS42L43 speaker amplifier shut down, overheated.");
  else if (amp & kAmpHot)
    base::logWarning("A CS42L43 speaker amplifier is hot.");
  if (amp & kAmpShortCircuit)
    base::logWarning("A CS42L43 speaker amplifier's output is short-circuited.");
  if (amp & kAmpSupplyFault)
    base::logWarning("A CS42L43 speaker amplifier's supply failed.");
  if (amp & kAmpClockFault)
    base::logWarning("A CS42L43 speaker amplifier's clock stopped while it played.");
  if (pll || amp)
    events_.notify();
  co_return true;
}

base::Async<bool> Cs42l43::attach(uint64_t patience, uint32_t after) {
  require(co_await bus_.waitAttached(number_, patience, after), "the CS42L43 did not attach");
  co_return true;
}

// The codec detaches as it resets, and comes back unnumbered.
base::Async<bool> Cs42l43::softReset() {
  auto before = bus_.attachments(number_);
  try {
    co_await write(kSoftReset, kSoftResetValue);
  } catch (const std::exception &) {
    // Resetting, it need not acknowledge the write that reset it.
  }
  co_await delay(executor_, 20000);
  co_return co_await attach(kResetPatience, before);
}

// An alert normally reports the interrupt; the register is read as well if none came in time.
base::Async<bool> Cs42l43::waitInterrupt(uint32_t &raised, uint32_t bits, uint64_t timeout) {
  if (!co_await events_.wait(timeout, [&] { return (raised & bits) == bits; })) {
    co_await takeInterrupts();
    require((raised & bits) == bits, "the CS42L43 did not finish in time");
    if (!std::exchange(warnedUnalerted_, true))
      base::logWarning("The CS42L43 raised an interrupt without an alert.");
  }
  raised &= ~bits;
  co_return true;
}

// The MCU starts the codec and, patched, hands it to the host. Boot stage 4 means the host has
// it; stage 3, that a patched MCU waits to be told to stop; stage 2, that it waits for its
// configuration, of which the host has none for it. Each step that resets the codec is followed
// by another look, as Linux's cs42l43_mcu_update does.
base::Async<bool> Cs42l43::bootMcu() {
  for (int step = 0; step < 5; ++step) {
    co_await read(kSoftInt);
    auto stage = co_await read(kBootStatus);
    auto revision = co_await read(kMcuRevision);
    uint32_t firmware = (revision & 0xf) << 12 | (revision & 0xf0) << 4 | (revision & 0xff00) >> 8;
    uint32_t bios = (((revision & 0xf0000) << 12) | ((revision & 0xf00000) << 4) |
                     ((revision & 0xff000000) >> 8)) >>
                    16;
    bool patched = firmware != 0x2001 || bios != 0;
    bool shadow = firmware >= 0x2200 || bios >= 0x1002;
    auto locked = (co_await read(kBootControl)) & kHardwareLocked;
    if (!step && !saidUp_)
      base::logInfo("CS42L43 MCU firmware %x, BIOS %x, boot stage %u%s.", firmware, bios, stage,
                    locked ? ", locked" : "");
    require(patched, "the CS42L43's MCU firmware is unpatched");
    if (stage == 4)
      co_return true;
    if (stage == 2) {
      co_await write(shadow ? kShadowNeedConfigs : kNeedConfigs, 0);
      auto deadline = now() + 20000;
      while (co_await read(kBootStatus) != 3) {
        require(now() < deadline, "the CS42L43's MCU did not reach boot stage 3");
        co_await delay(executor_, 5000);
      }
      continue;
    }
    require(stage == 3, "the CS42L43's MCU is in an unknown boot stage");
    require(firmware >= 0x2105 || bios >= 1, "the CS42L43's MCU is too old to stop");
    co_await write(kMissionMcuConfig, kMcuDisableValue);
    co_await write(kMissionSelection, 1);
    co_await write(kMcuInterrupt, kControlIndication);
    co_await write(kMcuInterrupt, 0);
    auto deadline = now() + 20000;
    while (!((co_await read(kSoftIntShadow)) & kControlApplied)) {
      require(now() < deadline, "the CS42L43's MCU did not stop");
      co_await delay(executor_, 5000);
    }
    // A reset clears what the MCU left behind.
    co_await softReset();
  }
  require(false, "the CS42L43's MCU did not hand the codec over");
  co_return false;
}

base::Async<bool> Cs42l43::start() {
  co_await attach(kAttachPatience);
  if (ready_)
    co_return true;
  auto devid = co_await read(kDevId);
  if (devid != kDevIdValue) {
    base::logError("The SoundWire codec is %06x, not a CS42L43.", devid);
    require(false, "the codec is not a CS42L43");
  }
  auto revision = co_await read(kRevId);
  co_await bootMcu();
  co_await bus_.write32(number_, kRevisionPatch);
  co_await bus_.write32(number_, kSpeakerPath);
  co_await bus_.write32(number_, kMicrophonePath);
  serialPort_ = microphones_ = false;
  // The SPI controller's FIFO thresholds, no watchdog, and stalling the clock rather than failing
  // while the FIFO waits.
  const SoundWire::Register spiSetup[] = {
      {kTransfer6, kSpiFifo - 1},
      {kTransfer7, kSpiFifo - 1},
      {kSpiConfig3, 0},
      {kSpiConfig4, kSpiStall},
  };
  co_await bus_.write32(number_, spiSetup);
  // Every interrupt masked but the PLL's and the speaker amplifiers', and none left raised.
  std::array<SoundWire::Register, kInterruptRegisters> masks;
  for (uint32_t index = 0; index < masks.size(); ++index)
    masks[index] = {kInterruptMasks + 4 * index, 0xffffffff};
  masks[(kPllInt - kInterrupts) / 4].value = ~(kPllReady | kPllLostLock);
  masks[(kAmpInt - kInterrupts) / 4].value = ~kAmpInterrupts;
  co_await bus_.write32(number_, masks);
  co_await takeInterrupts();
  pllRaised_ = ampRaised_ = 0;
  ready_ = true;
  if (std::exchange(saidUp_, true))
    base::logDebug("The CS42L43 reset, and is up again.");
  else
    base::logInfo("CS42L43 revision %02x is up.", revision);
  co_return true;
}

// The PLL takes the SoundWire clock, 9.6 MHz divided by 4, and the codec then runs from it rather
// than its oscillator; and the mixer core, through which every path goes.
base::Async<bool> Cs42l43::startClocks() {
  if (serialPort_ || microphones_)
    co_return true;
  co_await takeInterrupts();
  pllRaised_ &= ~kPllReady;
  const SoundWire::Register pll[] = {
      {kPllControl, kPllSourceSoundWire | kPllReferenceDivide},
      {kPllFraction, 0x50000000},
      {kPllCtrl, kPllBypass1029},
      {kPllCalibrationRatio, 0xa4},
      {kPllControl, kPllSourceSoundWire | kPllReferenceDivide | kPllReferenceOn},
      {kPllCtrl, kPllBypass1029 | kPllEnable},
  };
  co_await bus_.write32(number_, pll);
  co_await waitInterrupt(pllRaised_, kPllReady, 200000);
  co_await write(kOscillatorDivider, 0);
  co_await write(kMclkSource, 1);
  co_await delay(executor_, 5);
  co_return co_await write(kBlockEnable6, 1);
}

// The clocks, then the ASP's frame and bit clocks and its channels.
base::Async<bool> Cs42l43::startSerialPort() {
  co_await startClocks();
  serialPort_ = true;
  const SoundWire::Register path[] = {{kAspCtrl, 3}, {kAspRxEnable, 3}, {kAspTxEnable, 3}};
  co_return co_await bus_.write32(number_, path);
}

// As Linux's cs42l43_mic_ev turns the microphones on: muted until they run, and then up to their
// volume at the decimators' own pace.
base::Async<bool> Cs42l43::startMicrophones() {
  co_await startClocks();
  microphones_ = true;
  const SoundWire::Register path[] = {
      {kDecimatorVolume34, (kMicrophoneVolume & ~kMicrophoneFall) | kMicrophoneMute},
      {kBlockEnable3, kSecondPair},
      {kDecimatorVolume34, kMicrophoneVolume},
  };
  co_return co_await bus_.write32(number_, path);
}

base::Async<bool> Cs42l43::stopMicrophones() {
  co_await write(kBlockEnable3, 0);
  microphones_ = false;
  co_return co_await stopClocks();
}

base::Async<bool> Cs42l43::startAmplifiers() {
  co_await takeInterrupts();
  ampRaised_ &= ~kAmpsStarted;
  co_await write(kBlockEnable10, 3);
  co_return co_await waitInterrupt(ampRaised_, kAmpsStarted, 100000);
}

base::Async<bool> Cs42l43::stopAmplifiers() {
  co_await takeInterrupts();
  ampRaised_ &= ~kAmpsShutDown;
  co_await write(kBlockEnable10, 0);
  co_return co_await waitInterrupt(ampRaised_, kAmpsShutDown, 100000);
}

base::Async<bool> Cs42l43::stopSerialPort() {
  const SoundWire::Register path[] = {{kAspRxEnable, 0}, {kAspTxEnable, 0}, {kAspCtrl, 0}};
  co_await bus_.write32(number_, path);
  serialPort_ = false;
  co_return co_await stopClocks();
}

base::Async<bool> Cs42l43::stopClocks() {
  if (serialPort_ || microphones_)
    co_return true;
  const SoundWire::Register path[] = {{kBlockEnable6, 0}, {kMclkSource, 0}};
  co_await bus_.write32(number_, path);
  co_await delay(executor_, 5);
  const SoundWire::Register pll[] = {
      {kOscillatorDivider, 1},
      {kPllCtrl, kPllBypass1029},
      {kPllControl, kPllSourceSoundWire | kPllReferenceDivide},
  };
  co_return co_await bus_.write32(number_, pll);
}

// The FIFO takes 16 bytes at a time, packed into words first byte lowest; the controller asks
// for each next block once it has sent the last.
base::Async<bool> Cs42l43::spiSend(std::span<const uint8_t> bytes) {
  std::vector<SoundWire::Register> block;
  for (size_t at = 0; at < bytes.size(); at += kSpiFifo) {
    block.clear();
    auto end = std::min(bytes.size(), at + kSpiFifo);
    for (size_t word = at; word < end; word += 4) {
      uint32_t value = 0;
      for (size_t index = word; index < std::min(end, word + 4); ++index)
        value |= uint32_t{bytes[index]} << (8 * (index - word));
      block.push_back({kTxData, value});
    }
    block.push_back({kTransfer8, kTxReady});
    co_await bus_.write32(number_, block);
    auto deadline = now() + 20000;
    while (!((co_await bus_.read8(number_, kTransferStatus)) & kTxReady)) {
      require(now() < deadline, "the CS42L43's SPI controller did not send");
      co_await delay(executor_, 50);
    }
  }
  co_return true;
}

base::Async<bool> Cs42l43::spiReceive(std::span<uint8_t> bytes) {
  for (size_t at = 0; at < bytes.size(); at += kSpiFifo) {
    auto deadline = now() + 20000;
    while (!((co_await bus_.read8(number_, kTransferStatus)) & kRxReady)) {
      require(now() < deadline, "the CS42L43's SPI controller did not receive");
      co_await delay(executor_, 50);
    }
    auto end = std::min(bytes.size(), at + kSpiFifo);
    for (size_t word = at; word < end; word += 4) {
      auto value = co_await bus_.read32(number_, kRxData);
      for (size_t index = word; index < std::min(end, word + 4); ++index)
        bytes[index] = static_cast<uint8_t>(value >> (8 * (index - word)));
    }
    co_await write(kTransfer8, kRxReady);
  }
  co_return true;
}

base::Async<bool> Cs42l43::spi(unsigned device, std::span<const uint8_t> sent,
                               std::span<uint8_t> received) {
  require(device < 2 && sent.size() && sent.size() <= 65532 && received.size() <= 65532,
          "an SPI message is out of range");
  // The controller on, mode 0, and the device selected: by GPIO 1 for device 0, which also selects
  // the controller's second, absent, select so its first stays idle; by the controller's own for
  // device 1. Then the bytes to send.
  const SoundWire::Register start[] = {
      {kBlockEnable2, 1},
      {kSpiConfig1, device ? 0u : 1u},
      {kSpiClock, kSpiDivider},
      device ? SoundWire::Register{kSpiConfig2, 1}
             : SoundWire::Register{kGpioCtrl1, kGpioIdle & ~kGpio1Level},
      {kTransfer3, 0},
      {kTransfer4, static_cast<uint32_t>(sent.size() - 1)},
      {kTransfer1, 1},
  };
  bool sentAll = false, receivedAll = received.empty();
  try {
    co_await bus_.write32(number_, start);
    sentAll = co_await spiSend(sent);
    if (!received.empty()) {
      const SoundWire::Register reading[] = {
          {kTransfer3, 1},
          {kTransfer5, static_cast<uint32_t>(received.size() - 1)},
          {kTransfer1, 1},
      };
      co_await bus_.write32(number_, reading);
      receivedAll = co_await spiReceive(received);
    }
  } catch (const std::exception &) {
  }
  // The select released whatever happened.
  co_await write(device ? kSpiConfig2 : kGpioCtrl1, device ? 0 : kGpioIdle);
  require(sentAll && receivedAll, "an SPI message failed");
  co_return true;
}
} // namespace desktop::intelaudio
