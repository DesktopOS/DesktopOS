/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel audio controller: speakers and microphones on SoundWire
 *   Desktop Drivers
 **********************************************************/
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cmath>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <fstream>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <iterator>
#include <memory>
#include <optional>
#include <pci/pci.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

#include "../audio/input.h"
#include "../firmware/firmware.h"
#include "../hda/recording.h"
#include "../hda/ring.h"
#include "cirrusdsp.h"
#include "common.h"
#include "cs35l56.h"
#include "cs42l43.h"
#include "dsp.h"
#include "pipelines.h"
#include "soffiles.h"
#include "soundwire.h"

// The speakers and microphones of a laptop whose Intel audio controller reaches them over
// SoundWire, played and recorded through the controller's audio DSP. See
// drivers/intelaudio/README.md.
namespace desktop::intelaudio {
namespace {
using hda::Ring;
constexpr size_t kPageSize = 4096, kSlots = 8;
constexpr uint32_t kMaxFrames = 1024, kMinFrames = 128;
constexpr size_t kPayloadSize = kSlots * kPageSize;
// The descriptor lists of playback and of the recording share a page, and their samples follow.
constexpr size_t kBdlOffset = 0, kInputBdlOffset = kPageSize / 2, kPcmOffset = kPageSize;
constexpr size_t kInputPcmOffset = kPcmOffset + Ring::kPeriods * kPageSize;
constexpr size_t kDmaSize = kInputPcmOffset + Ring::kPeriods * kPageSize;
constexpr uint16_t kFormat = 0x11; // 48 kHz, stereo, signed 16-bit PCM.
// The 24 MHz wall clock's ticks in one frame of that format.
constexpr uint32_t kTicksPerFrame = 500;
// The tag of the playback stream and of the recording's, which are counted apart, and of the link
// side of each.
constexpr uint8_t kStreamTag = 1;
// The controller's first input stream, which records.
constexpr size_t kInputStream = 0x80;
// The controller's registers.
constexpr size_t kGcap = 0x00, kGctl = 0x08, kWakeEnable = 0x0c, kStateStatus = 0x0e;
constexpr size_t kLlch = 0x14, kIntctl = 0x20, kIntStatus = 0x24, kWallClock = 0x30;
constexpr size_t kPositionBase = 0x70;
// Each stream's DMA position, which for a stream decoupled from its link is the host's side.
constexpr size_t kDmaPosition = 0x1084;
constexpr uint32_t kReset = 1, kAcceptUnsolicited = 1u << 8, kGlobalInterrupt = 1u << 31;
constexpr uint32_t kControllerInterrupt = 1u << 30;
constexpr uint8_t kRun = 2, kStreamStatus = 0x1c, kDescriptorError = 0x10, kFifoError = 8;
// Lets the controller's link to memory sleep between transfers, which a recording cannot wait for.
constexpr size_t kPowerControl = 0x1030;
constexpr uint32_t kLinkSleeps = 1u << 13;
// Its capabilities: the processing pipe, which couples or decouples each stream from its link and
// the DSP; the software position in buffer, which stops a stream where its data ends; and the
// multi-link capability, one block per link, the SoundWire link's with a sublink per SoundWire
// link.
constexpr uint32_t kMultiLinkCapability = 2, kProcessingPipeCapability = 3, kPositionCapability = 4;
constexpr size_t kPipeControl = 4;
constexpr uint32_t kProcessingEnable = 1u << 30, kPipeInterrupt = 1u << 31;
// The link side of each stream the pipe decouples, after a block per stream: its control, with
// its reset, run and tag, and its format. The link side carries what the DSP's ALH gateway sends,
// 24 valid bits in 32 at 48 kHz in two channels.
constexpr size_t kLinkStreamBase = 0x10, kLinkStreamStride = 0x10, kLinkStreamFormat = 4;
constexpr uint32_t kLinkStreamReset = 1, kLinkStreamRun = 2, kLinkStreamTag = 0xfu << 20;
constexpr uint16_t kLinkFormat = 0x41;
constexpr size_t kLinkCap = 0x0, kLinkCtl = 0x4, kLinkStreams = 0x8, kLinkDevices = 0xc;
constexpr size_t kLinkSync = 0x1c, kLinkExtended = 0x20;
constexpr uint32_t kLinkAlternate = 1u << 28, kLinkInterrupts = 1u << 27, kLinkSyncs = 1u << 23;
constexpr uint32_t kSyncPeriodUpdate = 1u << 20;
constexpr uint32_t kLinkInterruptStatus = 1u << 31, kLinkInterruptEnable = 1u << 5;
// Each SoundWire link's registers, from the place the link's extended pointer gives: Intel's
// shim, whose PCMSyCM registers map a PDI to a stream, and its vendor-specific shim.
constexpr size_t kLinkStride = 0x8000, kVendorShim = 0x6000;
constexpr size_t kLinkClock = kVendorShim + 0x04, kActivity = kVendorShim + 0x0e;
constexpr size_t pcmChannelMap(unsigned pdi) { return 0x16 + 4 * pdi; }
constexpr uint16_t kRecords = 1u << 15;
// The SoundWire manager's port 3, through PDI 3, as Linux's DAI for the speakers uses, to the
// codec's port 6, 24-bit samples as the DSP's ALH gateway sends them. The codec is peripheral 6,
// the first of the numbers Linux gives those that may wake the bus, whose wakes come to the
// controller's STATESTS bits of the same numbers.
constexpr uint8_t kPdi = 3, kCodecNumber = 6;
constexpr SoundWire::Stream kSpeakerStream{kPdi, kCodecNumber, Cs42l43::kSpeakerPort,
                                           Cs42l43::kSpeakerChannels, 24};
// And the codec's port 1 to the manager's port 2, through PDI 2, for the microphones, whose DAI
// Linux makes before the speakers', in the column beside the speakers'.
constexpr uint8_t kMicrophonePdi = 2;
constexpr SoundWire::Stream kMicrophoneStream{kMicrophonePdi,
                                              kCodecNumber,
                                              Cs42l43::kMicrophonePort,
                                              Cs42l43::kMicrophoneChannels,
                                              24,
                                              6,
                                              true};
constexpr uint64_t kGpioPatience = 10'000'000;
// How long the amplifiers stay awake after a stream, as Linux's autosuspend delay for them, and
// how long the SoundWire bus then runs before its clock stops, as Linux's for the manager.
constexpr uint64_t kHibernateDelay = 300'000, kClockStopDelay = 3'000'000;
// The class that records, which the driver presents beside its own.
constexpr const char *kInputClass = "audio-input";
constexpr const char *kFirmwareDirectory = "/Desktop/Firmware/cirrus/";
constexpr const char *kFirmwareFile = "CS35L56_Rev4.5.9.wmfw";
constexpr const char *kDspDirectory = "/Desktop/Firmware/sof/";
constexpr const char *kDspFirmware = "sof-wcl.ri";
constexpr const char *kDspLibrary = "sof-wcl-openmodules.ri";
// The topology Linux plays the speakers with, and its host copier for PCM 2, "Speaker".
constexpr const char *kDspTopology = "sof-sdca-1amp-id2.tplg";
constexpr const char *kSpeakerHost = "host-copier.2.playback";
// The one it records from the microphones with, and its copier for the SoundWire link.
constexpr const char *kMicrophoneTopology = "sof-sdca-mic-id4.tplg";
constexpr const char *kMicrophoneLink = "alh-copier.Capture-SmartMic.0";
constexpr const char *kCalibrationVariable = "CirrusSmartAmpCalibrationData";
constexpr const char *kCalibrationVendor = "02f9af02-7734-4233-b43d-93fe5aa35db3";

// The machines whose speakers this driver knows: by the controller's PCI subsystem, the system
// name the tunings are filed under, and the SoundWire device of the codec under the controller's
// SNDW, whose function AF01 has the speaker ID pins.
struct Machine {
  uint16_t vendor, subsystem;
  const char *system, *codec;
};
constexpr Machine kMachines[] = {
    {0x1028, 0x0e53, "10280e53", "SWD6"}, // Dell XPS 13 DX13260
    {0x1028, 0x0e54, "10280e53", "SWD6"},
};

struct Descriptor {
  uint64_t address;
  uint32_t length;
  uint32_t interrupt;
};
static_assert(sizeof(Descriptor) == 16);
struct Completion {
  bool busy = false, done = false, canceled = false, leased = false;
  uint64_t lease = 0;
  std::coroutine_handle<> waiter;
};

std::vector<uint8_t> readFile(const char *directory, const std::string &name) {
  std::ifstream file(directory + name, std::ios::binary);
  if (!file.good()) {
    base::logError("Could not open %s%s.", directory, name.c_str());
    require(false, "a firmware file is missing");
  }
  return {std::istreambuf_iterator<char>(file), {}};
}

// The pins of the first GpioIo descriptor in a _CRS buffer, and the controller it names.
bool gpioPins(std::span<const uint8_t> resources, std::string &controller,
              std::vector<uint16_t> &pins) {
  for (size_t at = 0; at < resources.size();) {
    auto tag = resources[at];
    if (!(tag & 0x80)) {
      if ((tag & 0x78) == 0x78)
        return false;
      at += 1 + (tag & 7);
      continue;
    }
    if (at + 3 > resources.size())
      return false;
    size_t length = resources[at + 1] | resources[at + 2] << 8;
    if (at + 3 + length > resources.size())
      return false;
    auto descriptor = resources.subspan(at, 3 + length);
    if (tag == 0x8c && length >= 20 && descriptor[4] == 1) {
      size_t table = descriptor[14] | descriptor[15] << 8;
      size_t name = descriptor[17] | descriptor[18] << 8;
      size_t vendor = descriptor[19] | descriptor[20] << 8;
      if (table > name || name > descriptor.size() || vendor > descriptor.size())
        return false;
      for (size_t pin = table; pin + 2 <= name; pin += 2)
        pins.push_back(static_cast<uint16_t>(descriptor[pin] | descriptor[pin + 1] << 8));
      for (size_t index = name; index < descriptor.size() && descriptor[index]; ++index)
        controller.push_back(static_cast<char>(descriptor[index]));
      return !pins.empty() && !controller.empty();
    }
    at += 3 + length;
  }
  return false;
}

// An absolute namespace path as the ACPI service names devices: each segment four characters,
// padded with underscores, as AML stores them, so "\\_SB.GPI4" is "\\_SB_.GPI4". Empty for a
// relative path or a segment longer than four.
std::string canonicalPath(const std::string &path) {
  if (!path.starts_with('\\'))
    return {};
  std::string canonical = "\\";
  size_t at = 1;
  while (at <= path.size()) {
    auto end = std::min(path.find('.', at), path.size());
    auto segment = path.substr(at, end - at);
    if (segment.empty() || segment.size() > 4)
      return {};
    segment.resize(4, '_');
    if (canonical.size() > 1)
      canonical += '.';
    canonical += segment;
    at = end + 1;
  }
  return canonical;
}

struct BoundDevice : audio_input::Recorder {
  explicit BoundDevice(base::Executor &executor)
      : executor(executor), controls(executor), resumed(executor), streamStarted(executor),
        outputsChanged(executor), input(executor, *this) {}
  base::Executor &executor;
  base::AsyncMutex controls;
  std::string name;
  pci::Function pci;
  base::Pageset registers, dma, payload;
  base::Vmar registerMapping, dmaMapping, payloadMapping;
  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *configuration = nullptr, *bars[6] = {}, *mmio = nullptr;
  size_t mmioSize = 0, dspSize = 0;
  base::Device access;
  base::Interrupt interrupt;
  base::Timer timer;
  uint8_t *pool = nullptr;
  const uint8_t *samples = nullptr;
  uint64_t address = 0, nextLease = 0;
  unsigned streamIndex = 0, streams = 0, outputStreams = 0;
  bool wide = false;
  size_t stream = 0;
  uint32_t periodBytes = 0, observedClock = 0;
  uint64_t progressedAt = 0;
  Ring ring;
  std::array<Completion, kSlots> slots;
  void *owner = nullptr;
  bool dead = false, prepared = false, running = false, accepting = false;
  bool suspended = false, resumeRunning = false;
  std::optional<base::AsyncMutex::Guard> suspendHeld;
  base::Waiters resumed, streamStarted;

  // What firmware says of the speakers: the machine, the SoundWire link the codec is on and its
  // ID, the link's clock and its activity control, the speaker ID once read, and the amplifiers'
  // calibration.
  const Machine *machine = nullptr;
  std::string codecPath;
  unsigned link = 0;
  uint64_t codecId = 0;
  uint32_t clock = 0;
  uint16_t activity = 0;
  std::optional<unsigned> speakerId;
  std::vector<uint8_t> calibrations;
  // The processing pipe and software position capabilities, the link sides of the playback stream
  // and of the recording's in the pipe, the multi-link capability and its number of links, the
  // SoundWire link's block in it, the SoundWire link's registers, and the links' sync register
  // where they have hardware sync.
  volatile uint8_t *processingPipe = nullptr, *positions = nullptr, *linkStream = nullptr;
  volatile uint8_t *inputLinkStream = nullptr;
  volatile uint8_t *multiLinkCapability = nullptr, *multiLink = nullptr, *linkRegisters = nullptr;
  volatile uint8_t *linkSync = nullptr;
  unsigned links = 0;
  std::unique_ptr<Dsp> dsp;
  // The messages that build, run and take down the speakers' path on the DSP, and whether it is
  // built.
  sof::Path playback;
  bool built = false;
  // The microphones' path, empty where it could not be made, and their recording: `powered` while
  // it has the link, the DSP and the codec up, `built` while its path is on the DSP, `recording`
  // while it runs, and `failing` once it is being given up on.
  sof::Path microphones;
  struct Capture {
    bool powered = false, built = false, recording = false, failing = false, linkSlept = false;
    uint32_t periodBytes = 0;
    hda::Recording ring;
  } capture;
  bool resumeRecording = false;
  std::unique_ptr<SoundWire> bus;
  std::unique_ptr<Cs42l43> codec;
  std::array<std::unique_ptr<Cs35l56>, 2> amplifiers;
  // What the amplifiers were booted with, for booting one again that lost it while hibernating.
  halo::Firmware firmware;
  std::array<std::vector<uint8_t>, 2> tunings;
  // Whether the speakers' chain is up and powered for a stream, and whether its channels are on.
  bool powered = false, enabled = false;
  // Moves each time a stream ends, so only the last one's wait hibernates the amplifiers.
  uint64_t idleGeneration = 0;
  // Whether the SoundWire link is powered with its bus running, rather than down with its clock
  // stopped; and what moves each time the bus is used, so only the last use's wait stops it.
  bool linkAwake = false;
  uint64_t linkGeneration = 0;

  struct Output {
    std::string identifier, name, identity;
    bool operator==(const Output &) const = default;
  };
  std::vector<Output> outputs;
  uint32_t outputsGeneration = 1;
  base::Waiters outputsChanged;
  void publishOutputs(std::vector<Output> now) {
    if (now == outputs)
      return;
    outputs = std::move(now);
    if (!++outputsGeneration)
      ++outputsGeneration;
    outputsChanged.notify();
  }
  audio_input::InputDevice input;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;

  template <typename T> T read(size_t offset) const {
    return *reinterpret_cast<volatile const T *>(mmio + offset);
  }
  template <typename T> void write(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(mmio + offset) = value;
  }
  template <typename T> T readAt(volatile uint8_t *base, size_t offset) const {
    return *reinterpret_cast<volatile const T *>(base + offset);
  }
  template <typename T> void writeAt(volatile uint8_t *base, size_t offset, T value) {
    *reinterpret_cast<volatile T *>(base + offset) = value;
  }
  template <typename T>
  base::Async<bool> waitAt(volatile uint8_t *base, size_t offset, T mask, T expected) {
    auto deadline = now() + 100000;
    while (!dead) {
      if ((readAt<T>(base, offset) & mask) == expected)
        co_return true;
      if (now() >= deadline || !co_await sleep(executor, 100))
        break;
    }
    co_return false;
  }
  template <typename T> base::Async<bool> wait(size_t offset, T mask, T expected) {
    return waitAt<T>(mmio, offset, mask, expected);
  }
  void wake(Completion &completion) {
    if (completion.waiter)
      executor.ready(std::exchange(completion.waiter, {}));
  }
  void retirePayload() {
    if (payload.valid()) {
      payload.revoke();
      payloadMapping = {};
      payload = {};
    }
    samples = nullptr;
    for (auto &slot : slots) {
      slot.leased = false;
      slot.lease = 0;
    }
  }
  // As drivers/hda's: every mapping kept, the controller's DMA stopped and bus mastering off.
  void shutdown() {
    if (dead)
      return;
    dead = true;
    accepting = running = prepared = capture.recording = false;
    if (mmio) {
      write<uint32_t>(kIntctl, 0);
      if (stream)
        write<uint8_t>(stream, 0);
      if (capture.powered)
        write<uint8_t>(kInputStream, 0);
      for (auto *side : {linkStream, inputLinkStream})
        if (side)
          runLinkStream(side, false);
      if (bus)
        bus->stop();
      if (dsp)
        dsp->halt();
    }
    if (configuration) {
      auto *command = reinterpret_cast<volatile uint16_t *>(configuration + 4);
      *command = static_cast<uint16_t>(*command & ~uint16_t{4});
      (void)*command;
    }
    retirePayload();
    owner = nullptr;
    timer = {};
    interrupt = {};
    for (auto &slot : slots) {
      slot.canceled = true;
      wake(slot);
    }
    input.shutdown();
    streamStarted.notify();
    outputsChanged.notify();
    resumed.notify();
  }

  // Intel's traffic class selection, in the low three bits of TCSEL, which PciBus does not
  // restore after a suspend.
  void configureBus() { configuration[0x44] = static_cast<uint8_t>(configuration[0x44] & ~7); }

  // The controller's capability with `id`, from the list LLCH starts, as Linux's
  // hda_dsp_ctrl_get_caps walks it; or null.
  volatile uint8_t *findCapability(uint32_t id) {
    size_t capability = read<uint16_t>(kLlch);
    for (unsigned count = 0; capability && count < 11; ++count) {
      require(capability + 4 <= mmioSize, "an HDA capability is outside the registers");
      auto header = read<uint32_t>(capability);
      if (header == 0xffffffff)
        break;
      if (((header >> 16) & 0xfff) == id)
        return mmio + capability;
      capability = header & 0xffff;
    }
    return nullptr;
  }

  // Finds the multi-link capability's SoundWire link: the alternate link whose extended
  // capability is SoundWire's, with a sublink for each SoundWire link.
  void findLink() {
    auto *found = findCapability(kMultiLinkCapability);
    require(found, "the controller has no multi-link capability");
    multiLinkCapability = found;
    links = (readAt<uint32_t>(found, 4) & 0xf) + 1;
    for (unsigned index = 0; index < links; ++index) {
      auto *block = found + 0x40 + 0x40 * index;
      auto cap = readAt<uint32_t>(block, kLinkCap);
      auto extended = readAt<uint32_t>(block, kLinkExtended);
      if (!(cap & kLinkAlternate) || (extended >> 24) != 0)
        continue;
      unsigned sublinks = ((cap >> 20) & 7) + 1;
      require(link < sublinks, "the codec's SoundWire link is not the controller's");
      require(cap & kLinkInterrupts, "the SoundWire link cannot interrupt");
      size_t base = (extended & 0xfffff) + kLinkStride * link;
      require(base + kLinkStride <= mmioSize, "the SoundWire link's registers are not mapped");
      multiLink = block;
      linkRegisters = mmio + base;
      linkSync = (cap & kLinkSyncs) ? block + kLinkSync : nullptr;
      return;
    }
    require(false, "the controller has no SoundWire link");
  }

  // As Sound Open Firmware's hda_dsp_ctrl_init_chip: clock gating off while it resets, the reset,
  // unsolicited responses taken, stale status cleared, no position buffer, and no stream mapped to
  // any link; then, as hda_dsp_probe does, the processing pipe enabled for the DSP and its
  // interrupt.
  base::Async<bool> initialize() {
    configureBus();
    configuration[0x48] = static_cast<uint8_t>(configuration[0x48] & ~0x40);
    write<uint32_t>(kIntctl, 0);
    write<uint32_t>(kGctl, 0);
    require(co_await wait<uint32_t>(kGctl, kReset, 0), "HDA controller did not enter reset");
    co_await delay(executor, 500);
    write<uint32_t>(kGctl, kReset);
    require(co_await wait<uint32_t>(kGctl, kReset, kReset), "HDA controller did not leave reset");
    co_await delay(executor, 1000);
    write<uint32_t>(kGctl, read<uint32_t>(kGctl) | kAcceptUnsolicited);
    auto caps = read<uint16_t>(kGcap);
    require((caps >> 12) & 0xf, "HDA controller has no output stream");
    require((caps & 1) || address + kDmaSize <= uint64_t{1} << 32,
            "HDA controller cannot address its DMA allocation");
    wide = caps & 1;
    streamIndex = (caps >> 8) & 0xf;
    outputStreams = (caps >> 12) & 0xf;
    streams = ((caps >> 8) & 0xf) + outputStreams + ((caps >> 3) & 0x1f);
    stream = 0x80 + streamIndex * 0x20;
    require(kDmaPosition + 0x20 * streamIndex + 4 <= mmioSize,
            "the stream's DMA position is outside the registers");
    for (unsigned index = 0; index < streams; ++index)
      write<uint8_t>(0x80 + index * 0x20 + 3, kStreamStatus);
    write<uint16_t>(kStateStatus, 0x7fff);
    write<uint32_t>(kIntStatus, 0xffffffff);
    write<uint32_t>(kPositionBase, 0);
    write<uint32_t>(kPositionBase + 4, 0);
    findLink();
    // Every link's stream map cleared, as hda_bus_ml_reset_losidv does.
    for (unsigned index = 0; index < links; ++index)
      writeAt<uint16_t>(multiLinkCapability + 0x40 + 0x40 * index, kLinkStreams, 0);
    configuration[0x48] = static_cast<uint8_t>(configuration[0x48] | 0x40);
    processingPipe = findCapability(kProcessingPipeCapability);
    positions = findCapability(kPositionCapability);
    require(processingPipe && positions,
            "the controller has no processing pipe or software position capability");
    // As SOF's hda_dsp_stream_init numbers the link sides: after a block for each input and
    // output stream, the input streams' first.
    size_t linkStreams = static_cast<size_t>(processingPipe - mmio) + kLinkStreamBase +
                         kLinkStreamStride * (streamIndex + outputStreams);
    require(linkStreams + kLinkStreamStride * (streamIndex + 1) <= mmioSize,
            "the playback stream's link side is outside the registers");
    linkStream = mmio + linkStreams + kLinkStreamStride * streamIndex;
    inputLinkStream = streamIndex ? mmio + linkStreams : nullptr;
    writeAt<uint32_t>(processingPipe, kPipeControl,
                      readAt<uint32_t>(processingPipe, kPipeControl) | kProcessingEnable);
    writeAt<uint32_t>(processingPipe, kPipeControl,
                      readAt<uint32_t>(processingPipe, kPipeControl) | kPipeInterrupt);
    memset(pool, 0, kDmaSize);
    // The streams' interrupts, the SoundWire link's, and the controller's own, which wakes from its
    // peripherals come through.
    writeAt<uint32_t>(multiLink, kLinkCtl,
                      readAt<uint32_t>(multiLink, kLinkCtl) | kLinkInterruptEnable);
    write<uint32_t>(kIntctl, kGlobalInterrupt | kControllerInterrupt | uint32_t{1} << streamIndex |
                                 (streamIndex ? 1 : 0));
    co_return true;
  }

  // Powers the SoundWire link up as Linux's intel_ace2x.c does: its sublink, the crystal as its
  // clock, the period the links synchronize on, and the activity control firmware gives.
  base::Async<bool> powerLink() {
    auto power = uint32_t{1} << (16 + link), current = uint32_t{1} << (23 + link);
    writeAt<uint32_t>(multiLink, kLinkCtl, readAt<uint32_t>(multiLink, kLinkCtl) | power);
    require(co_await waitAt<uint32_t>(multiLink, kLinkCtl, current, current),
            "the SoundWire link did not power up");
    writeAt<uint32_t>(linkRegisters, kLinkClock,
                      readAt<uint32_t>(linkRegisters, kLinkClock) & ~(7u << 27));
    // The 38.4 MHz crystal's cycles in a period of the links' 4 kHz sync, less one.
    constexpr uint32_t kSyncPeriod = 38400 / 4 - 1;
    writeAt<uint32_t>(multiLink, kLinkSync,
                      (readAt<uint32_t>(multiLink, kLinkSync) & ~0xfffffu) | kSyncPeriod |
                          kSyncPeriodUpdate);
    require(co_await waitAt<uint32_t>(multiLink, kLinkSync, kSyncPeriodUpdate, 0),
            "the SoundWire link did not take its sync period");
    writeAt<uint16_t>(linkRegisters, kActivity, activity);
    co_await delay(executor, 10);
    co_return true;
  }

  void powerLinkDown() {
    if (multiLink)
      writeAt<uint32_t>(multiLink, kLinkCtl,
                        readAt<uint32_t>(multiLink, kLinkCtl) & ~(uint32_t{1} << (16 + link)));
  }

  // The link's peripherals that may wake it, by their numbers, which are their bits in STATESTS
  // and WAKEEN; and their wakes allowed, or not and any they raised cleared, as Linux's
  // intel_shim_wake does.
  uint16_t wakeSources() { return readAt<uint16_t>(multiLink, kLinkDevices + 2 * link); }
  void allowWakes(bool allow) {
    auto sources = wakeSources();
    auto enabled = read<uint16_t>(kWakeEnable);
    write<uint16_t>(kWakeEnable, allow ? enabled | sources : enabled & ~sources);
    if (!allow)
      write<uint16_t>(kStateStatus, sources);
  }

  // The link powered and its bus running again, the codec attached, and set up again if it reset
  // meanwhile.
  base::Async<bool> wakeLink() {
    if (linkAwake)
      co_return true;
    allowWakes(false);
    co_await powerLink();
    co_await bus->start();
    co_await codec->start();
    linkAwake = true;
    co_return true;
  }

  // As Linux's runtime suspend of the manager: once the bus has gone unused for kClockStopDelay
  // with nothing recording and the amplifiers hibernating, its clock stops, with the peripherals
  // prepared to wake it, and the link powers down. Where the clock does not stop, the link goes
  // down all the same, and the bus is reset as it comes back.
  base::Task sleepLinkWhenIdle(uint64_t generation) {
    co_await sleep(executor, kClockStopDelay);
    auto held = co_await controls.lock();
    if (dead || suspended || powered || capture.powered || !linkAwake ||
        generation != linkGeneration)
      co_return;
    for (auto &each : amplifiers)
      if (!each || !each->hibernating())
        co_return;
    bool stopped = false;
    try {
      stopped = co_await bus->stopClock();
    } catch (const std::exception &error) {
      base::logWarning("%s: the SoundWire clock did not stop: %s.", name.c_str(), error.what());
    }
    linkAwake = false;
    if (!stopped)
      bus->stop();
    powerLinkDown();
    allowWakes(stopped);
    // The DSP goes down after the link, as Linux's runtime suspend of the controller follows its
    // SoundWire managers'.
    try {
      if (dsp && dsp->running())
        co_await dsp->powerDown();
    } catch (const std::exception &error) {
      base::logWarning("%s: the DSP did not power down: %s.", name.c_str(), error.what());
    }
  }

  // A peripheral woke the link while its clock was stopped: the bus comes back for what it has to
  // report, and sleeps again once idle.
  base::Task wakeForPeripheral() {
    auto held = co_await controls.lock();
    if (dead || suspended || linkAwake)
      co_return;
    try {
      co_await wakeLink();
    } catch (const std::exception &error) {
      base::logError("%s: the SoundWire link did not wake: %s.", name.c_str(), error.what());
      co_return;
    }
    executor.spawn(sleepLinkWhenIdle(++linkGeneration));
  }

  // What the SoundWire link raised: the manager's interrupt, and a peripheral's wake.
  void takeLinkInterrupt() {
    if (!multiLink || !bus)
      return;
    if (readAt<uint32_t>(multiLink, kLinkCtl) & kLinkInterruptStatus)
      bus->interrupt();
    auto sources = wakeSources();
    if (read<uint16_t>(kStateStatus) & read<uint16_t>(kWakeEnable) & sources) {
      allowWakes(false);
      executor.spawn(wakeForPeripheral());
    }
  }

  // The speaker ID the codec's function pins give, low bit first, as Linux's spk-id-gpios.
  base::Async<unsigned> readSpeakerId() {
    if (speakerId)
      co_return *speakerId;
    auto firmware = co_await drivers::openFirmware(executor);
    require(firmware.valid(), "the ACPI service is not reachable");
    base::rpc::Client transport(executor, std::move(firmware), rpc::Acpi::kInterfaceId);
    rpc::Acpi::Client acpi(transport);
    transport.start();
    auto request = acpi.evaluateRequest();
    auto path = codecPath + ".AF01._CRS";
    request.setPath(path.c_str());
    auto answer = co_await request.send();
    transport.stop();
    require(answer.ok() && answer.results().getResult().isBuffer(),
            "the codec's function has no GPIO resources");
    auto buffer = answer.results().getResult().getBuffer();
    std::string controller;
    std::vector<uint16_t> pins;
    require(gpioPins(std::span(buffer.begin(), buffer.size()), controller, pins),
            "the codec's function describes no speaker ID pins");
    // GPIO controllers are known by their absolute paths, which this machine's resource gives
    // without the padding.
    controller = canonicalPath(controller);
    require(!controller.empty(), "the speaker ID's GPIO controller is not an absolute path");
    auto channel =
        co_await drivers::openByFirmwareName(executor, "gpio", controller, kGpioPatience);
    require(channel.valid(), "the speaker ID's GPIO controller has no driver");
    base::rpc::Client gpioTransport(executor, std::move(channel), rpc::Gpio::kInterfaceId);
    rpc::Gpio::Client gpio(gpioTransport);
    gpioTransport.start();
    unsigned id = 0;
    for (size_t index = 0; index < pins.size(); ++index) {
      auto read = gpio.readRequest();
      read.setPin(pins[index]);
      auto level = co_await read.send();
      require(level.ok(), "a speaker ID pin could not be read");
      id |= unsigned{level.results().getLevel()} << index;
    }
    gpioTransport.stop();
    speakerId = id;
    co_return id;
  }

  // The link, the bus, the codec and then each amplifier with its firmware, tuning and
  // calibration. Binding and waking run this while holding the controls.
  // After waking, the amplifiers that kept their firmware through hibernation are only woken, and
  // only those that lost it are booted again. Either way they hibernate until a stream needs them.
  base::Async<bool> bringUp() {
    auto began = now();
    if (!bus) {
      bus = std::make_unique<SoundWire>(executor, linkRegisters, linkSync, link, clock);
      // As Linux's new_peripheral_assigned: each number given is listed in the link's LSDIID,
      // which maps its wakes to STATESTS.
      bus->numbered = [this](uint8_t number) {
        auto at = kLinkDevices + 2 * link;
        writeAt<uint16_t>(multiLink, at,
                          static_cast<uint16_t>(readAt<uint16_t>(multiLink, at) | (1u << number)));
      };
      codec = std::make_unique<Cs42l43>(executor, *bus, kCodecNumber, codecId);
    }
    co_await wakeLink();
    // The DSP boots once the bus has started, as Linux's probe has it: the first time from its
    // files, which leaves the firmware and its libraries in IMR for later boots.
    if (!dsp) {
      Dsp::Files files{readFile(kDspDirectory, kDspFirmware), {}};
      files.libraries.push_back(readFile(kDspDirectory, kDspLibrary));
      dsp = std::make_unique<Dsp>(executor,
                                  Dsp::Controller{mmio, processingPipe, positions, bars[4], dspSize,
                                                  base::DeviceRef(access.handle()), streamIndex,
                                                  kStreamTag, wide},
                                  std::move(files));
      // The speakers' path, from the topology and the modules the firmware and its library
      // carry: the host's 16-bit stereo at 48 kHz through the playback stream's tag, and the
      // link's through the same tag to PDI 3.
      sof::Numbers numbers;
      sof::Topology topology;
      auto file = readFile(kDspDirectory, kDspTopology);
      const char *refused = sof::parseTopology(file, topology);
      if (!refused) {
        sof::PathParams params{48000, 2, 16, kStreamTag, kStreamTag, link, kPdi, true};
        refused = sof::buildPath(topology, dsp->images(), kSpeakerHost, params, numbers, playback);
      }
      if (refused) {
        base::logError("%s: %s: %s.", name.c_str(), kDspTopology, refused);
        require(false, "the speakers' path could not be built");
      }
      if (streamIndex)
        makeMicrophones(numbers);
    }
    co_await dsp->boot();

    auto id = co_await readSpeakerId();
    if (!amplifiers[0]) {
      auto file = readFile(kFirmwareDirectory, kFirmwareFile);
      if (auto refused = halo::parseFirmware(file, firmware)) {
        base::logError("%s: %s: %s.", name.c_str(), kFirmwareFile, refused);
        require(false, "the amplifiers' firmware was refused");
      }
      for (unsigned index = 0; index < amplifiers.size(); ++index) {
        tunings[index] = readFile(
            kFirmwareDirectory, std::string("cs35l56-b2-dsp1-misc-") + machine->system + "-spkid" +
                                    std::to_string(id) + (index ? "-ampr.bin" : "-ampl.bin"));
        amplifiers[index] =
            std::make_unique<Cs35l56>(executor, *codec, index, index, index ? "right" : "left");
        co_await amplifiers[index]->boot(firmware, tunings[index], calibrations);
      }
    } else {
      co_await wakeAmplifiers();
    }
    for (auto &each : amplifiers)
      co_await each->hibernate();
    executor.spawn(sleepLinkWhenIdle(++linkGeneration));
    base::logInfo("%s: the speakers are ready (speaker ID %u, %.1f s).", name.c_str(), id,
                  (now() - began) / 1e6);
    co_return true;
  }

  // The microphones' path, from PDI 2 and the link's input tag through their topology to the
  // host's 16-bit stereo at 48 kHz, with numbers the speakers' path does not have, and its
  // processing off, which is how Linux has it until told otherwise. The speakers do without it.
  void makeMicrophones(sof::Numbers &numbers) {
    const char *refused = "it could not be read";
    try {
      sof::Topology topology;
      auto file = readFile(kDspDirectory, kMicrophoneTopology);
      refused = sof::parseTopology(file, topology);
      if (!refused) {
        sof::PathParams params{48000, 2, 16, kStreamTag, kStreamTag, link, kMicrophonePdi, false};
        refused =
            sof::buildPath(topology, dsp->images(), kMicrophoneLink, params, numbers, microphones);
      }
    } catch (const std::exception &) {
    }
    if (refused) {
      microphones = {};
      base::logError("%s: no microphones: %s: %s.", name.c_str(), kMicrophoneTopology, refused);
    }
  }

  // Each hibernating amplifier woken, or booted again where it lost its firmware.
  base::Async<bool> wakeAmplifiers() {
    for (unsigned index = 0; index < amplifiers.size(); ++index) {
      auto &amplifier = *amplifiers[index];
      if (!amplifier.hibernating())
        continue;
      if (!co_await amplifier.wake())
        co_await amplifier.boot(firmware, tunings[index], calibrations);
    }
    co_return true;
  }

  // The amplifiers hibernate once no stream has used them for kHibernateDelay, unless another
  // stream ended meanwhile, whose own wait decides.
  base::Task hibernateWhenIdle(uint64_t generation) {
    co_await sleep(executor, kHibernateDelay);
    auto held = co_await controls.lock();
    if (dead || suspended || powered || generation != idleGeneration)
      co_return;
    try {
      for (auto &each : amplifiers)
        co_await each->hibernate();
    } catch (const std::exception &error) {
      base::logWarning("%s: the amplifiers did not hibernate: %s.", name.c_str(), error.what());
      co_return;
    }
    executor.spawn(sleepLinkWhenIdle(++linkGeneration));
  }

  // The speakers' volume, which the amplifiers apply after the DSP, so the speakers' compressor
  // sees what it was tuned for: in quarter decibels, from 0 down to their quietest.
  base::Async<bool> setVolume(float decibels) {
    auto quarters = static_cast<int>(std::lround(std::clamp(decibels, -100.0f, 0.0f) * 4));
    for (auto &each : amplifiers)
      if (each)
        co_await each->setVolume(quarters);
    co_return true;
  }

  // The speaker chain powered for a stream: the SoundWire ports prepared, the codec's clocks and
  // serial port, the amplifiers playing, then the codec's own amplifiers.
  base::Async<bool> powerUp() {
    ++idleGeneration;
    ++linkGeneration;
    co_await wakeLink();
    co_await dsp->boot();
    co_await wakeAmplifiers();
    co_await bus->prepare(kSpeakerStream);
    co_await codec->startSerialPort();
    for (auto &each : amplifiers)
      co_await each->play();
    co_await codec->startAmplifiers();
    powered = true;
    co_return true;
  }

  // The chain powered down once the stream has stopped and its SoundWire ports are unprepared.
  base::Async<bool> powerDown() {
    powered = false;
    co_await codec->stopAmplifiers();
    for (auto &each : amplifiers)
      co_await each->pause();
    co_await codec->stopSerialPort();
    executor.spawn(hibernateWhenIdle(++idleGeneration));
    co_return true;
  }

  // Decouples the stream at `offset`, `index` among all the controller's, from its link by the
  // processing pipe, so it carries samples between memory and the DSP's host gateway with
  // kStreamTag, and gives it a ring of periods of `bytes`: its descriptors at `descriptors` and its
  // samples, silent, at `pcm`, a page to a period.
  base::Async<bool> layOut(size_t offset, unsigned index, size_t descriptors, size_t pcm,
                           uint32_t bytes) {
    writeAt<uint32_t>(processingPipe, kPipeControl,
                      readAt<uint32_t>(processingPipe, kPipeControl) | uint32_t{1} << index);
    write<uint8_t>(offset, 0);
    require(co_await wait<uint8_t>(offset, kRun, 0), "HDA stream did not stop");
    write<uint8_t>(offset, 1);
    require(co_await wait<uint8_t>(offset, 1, 1), "HDA stream did not enter reset");
    write<uint8_t>(offset, 0);
    require(co_await wait<uint8_t>(offset, 1, 0), "HDA stream did not leave reset");
    memset(pool + pcm, 0, Ring::kPeriods * kPageSize);
    auto *bdl = reinterpret_cast<Descriptor *>(pool + descriptors);
    for (unsigned period = 0; period < Ring::kPeriods; ++period)
      bdl[period] = {address + pcm + period * kPageSize, bytes, 1};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write<uint32_t>(offset + 0x18, static_cast<uint32_t>(address + descriptors));
    write<uint32_t>(offset + 0x1c, static_cast<uint32_t>((address + descriptors) >> 32));
    write<uint32_t>(offset + 8, bytes * Ring::kPeriods);
    write<uint16_t>(offset + 0x0c, Ring::kPeriods - 1);
    write<uint16_t>(offset + 0x12, kFormat);
    write<uint8_t>(offset + 2, kStreamTag << 4);
    write<uint8_t>(offset + 3, kStreamStatus);
    write<uint8_t>(offset, 0x1c);
    co_return true;
  }
  // The stream coupled to its link again.
  void couple(unsigned index) {
    writeAt<uint32_t>(processingPipe, kPipeControl,
                      readAt<uint32_t>(processingPipe, kPipeControl) & ~(uint32_t{1} << index));
  }

  // The link side of a stream, as hda_link_dma_hw_params has it: stopped, reset, then given the tag
  // and the format.
  base::Async<bool> configureLinkStream(volatile uint8_t *side) {
    auto control = readAt<uint32_t>(side, 0) & ~kLinkStreamRun;
    writeAt<uint32_t>(side, 0, control | kLinkStreamReset);
    co_await delay(executor, 3);
    require(co_await waitAt<uint32_t>(side, 0, kLinkStreamReset, kLinkStreamReset),
            "the link stream did not enter reset");
    writeAt<uint32_t>(side, 0, control & ~kLinkStreamReset);
    co_await delay(executor, 3);
    require(co_await waitAt<uint32_t>(side, 0, kLinkStreamReset, 0),
            "the link stream did not leave reset");
    control = readAt<uint32_t>(side, 0) & ~(kLinkStreamRun | kLinkStreamTag);
    writeAt<uint32_t>(side, 0, control | uint32_t{kStreamTag} << 20);
    writeAt<uint16_t>(side, kLinkStreamFormat, kLinkFormat);
    co_return true;
  }
  void runLinkStream(volatile uint8_t *side, bool run) {
    auto control = readAt<uint32_t>(side, 0);
    writeAt<uint32_t>(side, 0, run ? control | kLinkStreamRun : control & ~kLinkStreamRun);
  }
  // Has a PDI carry channels 0 and 1 of the link stream with kStreamTag, one that plays, or one
  // that records with kRecords; or none.
  void mapChannels(unsigned pdi, uint16_t direction) {
    writeAt<uint16_t>(linkRegisters, pcmChannelMap(pdi), 0);
    writeAt<uint16_t>(linkRegisters, pcmChannelMap(pdi),
                      static_cast<uint16_t>(0 | 1 << 4 | kStreamTag << 8 | direction));
  }

  base::Async<bool> sendAll(const std::vector<sof::Message> &messages) {
    for (auto &message : messages)
      co_await dsp->run(message);
    co_return true;
  }

  // The speakers' stream through the DSP, as Linux's SOF sets it up: the controller's first output
  // stream carries the samples from memory to the DSP's host gateway, and the stream's link side,
  // with the same tag among the link's own, carries what the pipelines make from the DSP's ALH
  // gateway to the SoundWire link, whose stream map takes the tag and whose PCMSyCM for PDI 3 takes
  // the tag's two channels. Then the pipelines are built. The DSP is booted already, so its loader
  // no longer needs the stream.
  base::Async<bool> configureStream(uint32_t frames) {
    periodBytes = frames * 4;
    ring.reset(periodBytes);
    co_await layOut(stream, streamIndex, kBdlOffset, kPcmOffset, periodBytes);
    co_await configureLinkStream(linkStream);
    writeAt<uint16_t>(multiLink, kLinkStreams,
                      readAt<uint16_t>(multiLink, kLinkStreams) | (1u << kStreamTag));
    mapChannels(kPdi, 0);
    co_await sendAll(playback.setup);
    built = true;
    co_return true;
  }

  // As Linux starts it: the SoundWire stream, the link side's DMA, the pipelines from the link's
  // end, and then the host's DMA.
  base::Async<bool> startStream() {
    co_await bus->enable(kSpeakerStream);
    enabled = true;
    runLinkStream(linkStream, true);
    co_await sendAll(playback.startLink);
    co_await sendAll(playback.startHost);
    observedClock = read<uint32_t>(kWallClock);
    progressedAt = now();
    running = true;
    streamStarted.notify();
    write<uint8_t>(stream, 0x1c | kRun);
    require(co_await wait<uint8_t>(stream, kRun, kRun), "HDA stream did not start");
    co_return true;
  }

  // As Linux stops it: the pipelines paused from the host's end, the link side's DMA and the
  // SoundWire stream stopped, then the host's DMA; then the pipelines taken down, the link given
  // up and the stream coupled again, and the chain powered down.
  base::Async<bool> stopStream() {
    running = false;
    if (built) {
      co_await sendAll(playback.stopHost);
      co_await sendAll(playback.stopLink);
    }
    if (linkStream)
      runLinkStream(linkStream, false);
    if (powered)
      co_await bus->disable(kSpeakerStream);
    enabled = false;
    write<uint8_t>(stream, 0);
    require(co_await wait<uint8_t>(stream, kRun, 0), "HDA stream did not stop");
    if (built) {
      built = false;
      co_await sendAll(playback.teardown);
    }
    writeAt<uint16_t>(multiLink, kLinkStreams,
                      readAt<uint16_t>(multiLink, kLinkStreams) & ~(1u << kStreamTag));
    writeAt<uint16_t>(linkRegisters, pcmChannelMap(kPdi), 0);
    couple(streamIndex);
    if (powered)
      co_await powerDown();
    co_return true;
  }

  // The microphones' stream, as Linux's SOF sets it up and starts it: the SoundWire ports and the
  // codec's microphones; the controller's first input stream, its link side and the pipelines, as
  // the speakers' are, but that the link's stream map lists only tags that play; then the host's
  // end of the pipelines and its DMA, the SoundWire stream, the link side's DMA and the link's end
  // of the pipelines, so that sound comes in only once everything after it takes it. The caller
  // holds controls, here and in stopInput, which follows a start that failed too.
  base::Async<bool> startInput() {
    ++linkGeneration;
    capture.powered = true;
    capture.failing = false;
    co_await wakeLink();
    co_await dsp->boot();
    // As hda_dsp_stream_get does for a recording.
    auto power = read<uint32_t>(kPowerControl);
    capture.linkSlept = power & kLinkSleeps;
    write<uint32_t>(kPowerControl, power & ~kLinkSleeps);
    co_await bus->prepare(kMicrophoneStream);
    co_await codec->startMicrophones();
    co_await layOut(kInputStream, 0, kInputBdlOffset, kInputPcmOffset, capture.periodBytes);
    co_await configureLinkStream(inputLinkStream);
    mapChannels(kMicrophonePdi, kRecords);
    capture.built = true;
    co_await sendAll(microphones.setup);
    co_await sendAll(microphones.startHost);
    write<uint8_t>(kInputStream, 0x1c | kRun);
    require(co_await wait<uint8_t>(kInputStream, kRun, kRun), "HDA input stream did not start");
    co_await bus->enable(kMicrophoneStream);
    runLinkStream(inputLinkStream, true);
    co_await sendAll(microphones.startLink);
    capture.ring.start(capture.periodBytes, read<uint32_t>(kWallClock), now());
    capture.recording = true;
    streamStarted.notify();
    co_return true;
  }

  // As Linux stops it: the link's end of the pipelines paused, the link side's DMA and the
  // SoundWire stream stopped, the host's end paused and its DMA stopped, then the pipelines taken
  // down and the codec's microphones off. Every step is taken, whether or not those before it
  // worked, since the speakers go on; the first that failed is told of.
  base::Async<bool> stopInput() {
    capture.recording = false;
    if (!std::exchange(capture.powered, false))
      co_return true;
    bool told = false;
    auto attempt = [&](base::Async<bool> &&step) -> base::Async<bool> {
      try {
        co_await step;
      } catch (const std::exception &error) {
        if (!std::exchange(told, true))
          base::logWarning("%s: the microphones did not stop cleanly: %s.", name.c_str(),
                           error.what());
      }
      co_return true;
    };
    auto built = std::exchange(capture.built, false) && dsp && dsp->running();
    if (built)
      co_await attempt(sendAll(microphones.stopLink));
    runLinkStream(inputLinkStream, false);
    co_await attempt(bus->disable(kMicrophoneStream));
    if (built)
      co_await attempt(sendAll(microphones.stopHost));
    write<uint8_t>(kInputStream, 0);
    if (!co_await wait<uint8_t>(kInputStream, kRun, 0))
      base::logWarning("%s: the HDA input stream did not stop.", name.c_str());
    if (built)
      for (auto &message : microphones.teardown)
        co_await attempt(dsp->run(message));
    writeAt<uint16_t>(linkRegisters, pcmChannelMap(kMicrophonePdi), 0);
    couple(0);
    if (capture.linkSlept)
      write<uint32_t>(kPowerControl, read<uint32_t>(kPowerControl) | kLinkSleeps);
    co_await attempt(codec->stopMicrophones());
    if (!suspended)
      executor.spawn(sleepLinkWhenIdle(++linkGeneration));
    co_return true;
  }

  base::Async<SystemCallError> startRecording(const std::string &, uint32_t,
                                              uint32_t frames) override {
    auto held = co_await controls.lock();
    if (dead)
      co_return SystemCallError::kCanceled;
    capture.periodBytes = frames * audio_input::kFrameBytes;
    if (!co_await tryInput())
      co_return SystemCallError::kNotReady;
    co_return SystemCallError::kSuccess;
  }
  // Starts recording, or leaves the microphones off, saying why.
  base::Async<bool> tryInput() {
    std::string failure;
    try {
      co_await startInput();
    } catch (const std::exception &error) {
      failure = error.what();
    }
    if (failure.empty())
      co_return true;
    base::logError("%s: the microphones did not start: %s.", name.c_str(), failure.c_str());
    if (!dead)
      co_await stopInput();
    co_return false;
  }
  base::Async<bool> stopRecording() override {
    auto held = co_await controls.lock();
    if (!dead)
      co_await stopInput();
    co_return true;
  }
  // Ends a recording that failed, leaving playback alone.
  base::Task abandonInput() {
    auto held = co_await controls.lock();
    if (dead || !capture.recording || !capture.failing)
      co_return;
    co_await stopInput();
    input.ended(SystemCallError::kTimedOut);
  }
  // As drivers/hda's: hands over the periods recorded since the last look, from where progress is
  // called. The position is the host side's.
  void collectInput() {
    if (!capture.recording || capture.failing || suspended || dead)
      return;
    auto status = read<uint8_t>(kInputStream + 3);
    if (status & kFifoError)
      base::logDebug("%s: the HDA input stream overran.", name.c_str());
    auto position = read<uint32_t>(kDmaPosition);
    std::atomic_thread_fence(std::memory_order_acquire);
    auto *failure =
        capture.ring.look(position, read<uint32_t>(kWallClock), now(),
                          [&](unsigned index, uint64_t time, uint64_t lost) {
                            if (lost)
                              base::logWarning("%s: %llu recorded frames were lost.", name.c_str(),
                                               static_cast<unsigned long long>(lost));
                            input.deliver(pool + kInputPcmOffset + index * kPageSize, time, lost);
                          });
    if (status & kDescriptorError)
      failure = "the HDA stream failed";
    if (failure) {
      base::logError("%s: recording failed: %s (status %#x, position %#x).", name.c_str(), failure,
                     status, position);
      capture.failing = true;
      executor.spawn(abandonInput());
    }
  }

  // As drivers/hda's: the wall clock counts the wraps a late observation cannot see in the
  // position.
  bool progress() {
    if (!running || dead)
      return !dead;
    auto status = read<uint8_t>(stream + 3);
    if (status & 0x18) {
      base::logError("%s: the HDA stream failed (status %#x).", name.c_str(), status);
      shutdown();
      return false;
    }
    auto clock = read<uint32_t>(kWallClock);
    auto elapsed = static_cast<uint32_t>(clock - observedClock);
    if (elapsed >= periodBytes / 4 * Ring::kPeriods * kTicksPerFrame / 2)
      base::logWarning("%s: %u ms passed between position reads; playback may have skipped.",
                       name.c_str(), elapsed / 24000);
    auto position = read<uint32_t>(kDmaPosition + 0x20 * streamIndex);
    bool moved = false;
    auto played = [&](unsigned index, int slotIndex) {
      moved = true;
      memset(pool + kPcmOffset + index * kPageSize, 0, periodBytes);
      if (slotIndex >= 0) {
        auto &slot = slots[slotIndex];
        slot.done = true;
        wake(slot);
      }
    };
    bool okay = ring.advance(position, uint64_t{elapsed} / kTicksPerFrame * 4, played);
    if (!okay) {
      base::logError("%s: DMA position %#x is outside its playback ring.", name.c_str(), position);
      shutdown();
      return false;
    }
    observedClock = clock;
    if (moved)
      progressedAt = now();
    if (now() - progressedAt >= 500000) {
      base::logError("%s: DMA position stopped advancing at %#x.", name.c_str(), position);
      shutdown();
      return false;
    }
    return true;
  }

  base::Async<SystemCallError> release() {
    accepting = false;
    try {
      co_await stopStream();
    } catch (const std::exception &error) {
      base::logError("%s: the speakers did not stop: %s.", name.c_str(), error.what());
      shutdown();
      co_return SystemCallError::kCanceled;
    }
    for (auto &slot : slots) {
      if (slot.busy && !slot.done) {
        slot.canceled = true;
        wake(slot);
      }
    }
    retirePayload();
    prepared = false;
    owner = nullptr;
    co_return SystemCallError::kSuccess;
  }

  // Stops playback and recording where they are and takes the controls until the speakers are back.
  // Queued periods complete as played, as drivers/hda's do. The link goes down with the controller.
  base::Async<bool> suspend() {
    suspendHeld.emplace(co_await controls.lock());
    suspended = true;
    resumeRunning = running;
    resumeRecording = capture.recording;
    if (dead)
      co_return true;
    (void)progress();
    if (!dead)
      co_await stopInput();
    try {
      co_await stopStream();
    } catch (const std::exception &error) {
      base::logWarning("%s: the speakers did not stop for suspend: %s.", name.c_str(),
                       error.what());
    }
    for (auto &slot : slots) {
      if (slot.busy && !slot.done) {
        slot.done = true;
        wake(slot);
      }
    }
    // As Linux's system suspend does, through the amplifiers' runtime suspend.
    try {
      for (auto &each : amplifiers)
        if (each)
          co_await each->hibernate();
    } catch (const std::exception &error) {
      base::logWarning("%s: the amplifiers did not hibernate for suspend: %s.", name.c_str(),
                       error.what());
    }
    // As Linux's system suspend: the DSP down, with its context saved for booting from IMR, and
    // the processing pipe off.
    try {
      if (dsp && dsp->running())
        co_await dsp->powerDown();
    } catch (const std::exception &error) {
      base::logWarning("%s: the DSP did not power down for suspend: %s.", name.c_str(),
                       error.what());
    }
    if (processingPipe)
      writeAt<uint32_t>(processingPipe, kPipeControl,
                        readAt<uint32_t>(processingPipe, kPipeControl) &
                            ~(kProcessingEnable | kPipeInterrupt));
    // As Linux's system suspend of the manager: a link whose clock stopped is already down, and
    // only its wakes are taken away.
    write<uint32_t>(kIntctl, 0);
    allowWakes(false);
    if (bus)
      bus->stop();
    linkAwake = false;
    powerLinkDown();
    co_return true;
  }

  // Waking reset the controller, and may have taken the codec's and the amplifiers' power: all
  // of it is brought up again in its own task, so the Device Manager is not held, and an amplifier
  // that lost its firmware while hibernating has it downloaded again, which takes seconds.
  // Submissions wait for it.
  base::Task restart() {
    if (!dead) {
      try {
        configureBus();
        const char *reason = nullptr;
        if (!pci.programOneVector(bars, messageAddress, messageData, reason))
          throw std::runtime_error(reason ? reason : "MSI programming failed");
        co_await initialize();
        co_await bringUp();
        if (prepared) {
          co_await powerUp();
          co_await configureStream(periodBytes / 4);
        }
        if (resumeRunning)
          co_await startStream();
        if (resumeRecording && !co_await tryInput())
          input.ended(SystemCallError::kTimedOut);
      } catch (const std::exception &error) {
        base::logError("%s: the speakers did not come back after waking: %s.", name.c_str(),
                       error.what());
        shutdown();
      }
    }
    suspended = false;
    suspendHeld.reset();
    resumed.notify();
  }
};

class Completed {
public:
  Completed(BoundDevice &device, Completion &completion)
      : device_(device), completion_(completion) {}
  bool await_ready() const { return completion_.done || completion_.canceled || device_.dead; }
  void await_suspend(std::coroutine_handle<> waiter) { completion_.waiter = waiter; }
  void await_resume() const {}

private:
  BoundDevice &device_;
  Completion &completion_;
};

base::Task pump(BoundDevice &device) {
  while (!device.dead) {
    auto status = co_await base::Awaitable(device.executor, device.interrupt.handle());
    if (device.dead)
      co_return;
    if (status != SystemCallError::kSuccess) {
      device.shutdown();
      co_return;
    }
    // As Sound Open Firmware's handler: the controller's interrupt off while its sources are
    // taken, so any raised meanwhile is signaled again as it comes back on.
    device.write<uint32_t>(kIntctl, device.read<uint32_t>(kIntctl) & ~kGlobalInterrupt);
    if (!device.progress())
      co_return;
    device.collectInput();
    device.write<uint8_t>(device.stream + 3, kStreamStatus);
    if (device.capture.powered)
      device.write<uint8_t>(kInputStream + 3, kStreamStatus);
    // The wait in watchdog moves with the timer.
    if (device.capture.recording && device.capture.ring.soon())
      device.timer.setAfter(std::chrono::microseconds(1000));
    if (device.dsp)
      device.dsp->interrupt();
    device.takeLinkInterrupt();
    device.interrupt.acknowledge();
    device.write<uint32_t>(kIntctl, device.read<uint32_t>(kIntctl) | kGlobalInterrupt);
  }
}

base::Task watchdog(BoundDevice &device) {
  while (!device.dead) {
    auto recording = device.capture.recording;
    if (!device.running && !recording) {
      co_await device.streamStarted;
      continue;
    }
    auto bytes = std::min(device.running ? device.periodBytes : UINT32_MAX,
                          recording ? device.capture.periodBytes : UINT32_MAX);
    auto delay = std::clamp<uint32_t>(bytes * 1000000ull / 4 / 48000 / 2, 1000, 10000);
    if (recording && device.capture.ring.soon())
      delay = 1000;
    device.timer.setAfter(std::chrono::microseconds(delay));
    auto status = co_await base::Awaitable(device.executor, device.timer.handle());
    if (device.dead)
      co_return;
    if (status != SystemCallError::kSuccess || !device.progress()) {
      device.shutdown();
      co_return;
    }
    device.collectInput();
  }
}

// Brings the speakers up after binding, holding the controls, and lists them and the microphones
// once they play.
base::Task bringUpAfterBinding(BoundDevice &device) {
  auto held = co_await device.controls.lock();
  try {
    co_await device.bringUp();
    device.publishOutputs({{"speakers", "Speakers", "intelaudio:" + device.name}});
    if (!device.microphones.setup.empty())
      device.input.publish(
          {{"microphones", "Microphone", "intelaudio:" + device.name + ":microphones"}});
  } catch (const std::exception &error) {
    base::logError("%s: the speakers are not available: %s.", device.name.c_str(), error.what());
    device.shutdown();
  }
}

class AudioService : public rpc::AudioOutput::Service {
public:
  explicit AudioService(BoundDevice &device) : device_(device) {}
  base::rpc::Handled info(InfoContext context) override {
    if (device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto rates = context.results().initSampleRates(1);
    rates.set(0, 48000);
    context.results().setMinPeriodFrames(kMinFrames);
    context.results().setMaxPeriodFrames(kMaxFrames);
    context.results().setQueuePeriods(kSlots);
    context.reply();
    co_return;
  }
  base::rpc::Handled configure(ConfigureContext context) override {
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    for (auto &slot : device_.slots)
      if (slot.busy) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
    auto output = context.params().getOutput();
    auto listed =
        std::find_if(device_.outputs.begin(), device_.outputs.end(),
                     [&](const auto &each) { return !output.size() || output == each.identifier; });
    if (listed == device_.outputs.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto frames = context.params().getPeriodFrames();
    if (frames < kMinFrames || frames > kMaxFrames || context.params().getSampleRate() != 48000) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    base::Pageset shared;
    try {
      device_.payload = base::Pageset::create(kPayloadSize, kPagesetRevocable);
      device_.payload.alloc(0, kPayloadSize);
      device_.payloadMapping = base::Vmar::reserve(kCurrentAddressSpace, kPayloadSize);
      device_.samples = reinterpret_cast<const uint8_t *>(
          device_.payloadMapping.map(device_.payload, kPayloadSize, MemoryPermissions::kRead));
      shared = device_.payload.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                         PagesetRights::kObserve | PagesetRights::kRead |
                                         PagesetRights::kWrite);
      co_await device_.powerUp();
      co_await device_.configureStream(frames);
    } catch (const std::exception &error) {
      base::logError("%s: audio configuration failed: %s.", device_.name.c_str(), error.what());
      device_.shutdown();
      context.fail(base::errorOf(error));
      co_return;
    }
    device_.owner = this;
    device_.prepared = device_.accepting = true;
    context.handles.pages = std::move(shared);
    if (context.reply() != SystemCallError::kSuccess)
      co_await stopDevice();
    co_return;
  }
  base::rpc::Handled acquire(AcquireContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    size_t index = 0;
    while (index < kSlots && (device_.slots[index].busy || device_.slots[index].leased))
      ++index;
    if (index == kSlots) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (device_.nextLease == UINT64_MAX) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    auto &slot = device_.slots[index];
    slot.leased = true;
    slot.lease = ++device_.nextLease;
    context.results().setBuffer(index);
    context.results().setLease(slot.lease);
    context.results().setOffset(index * kPageSize);
    context.results().setCapacityFrames(device_.periodBytes / 4);
    if (context.reply() != SystemCallError::kSuccess) {
      slot.leased = false;
      slot.lease = 0;
    }
    co_return;
  }
  base::rpc::Handled discard(DiscardContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto index = context.params().getBuffer();
    if (index >= kSlots || !device_.slots[index].leased ||
        device_.slots[index].lease != context.params().getLease()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    device_.slots[index].leased = false;
    device_.slots[index].lease = 0;
    context.reply();
    co_return;
  }
  base::rpc::Handled submit(SubmitContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto index = context.params().getBuffer();
    if (index >= kSlots) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto &slot = device_.slots[index];
    if (!slot.leased || slot.lease != context.params().getLease()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    slot.leased = false;
    slot.lease = 0;
    if (context.params().getFrames() != device_.periodBytes / 4) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    slot.done = slot.canceled = false;
    slot.busy = true;
    while (device_.suspended && !device_.dead) {
      co_await device_.resumed;
    }
    if (slot.canceled || !device_.progress()) {
      slot.busy = false;
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto period = device_.ring.append(static_cast<int>(index), device_.running);
    if (period < 0) {
      slot.busy = false;
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    slot.done = slot.canceled = false;
    std::atomic_thread_fence(std::memory_order_acquire);
    memcpy(device_.pool + kPcmOffset + period * kPageSize, device_.samples + index * kPageSize,
           device_.periodBytes);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    co_await Completed(device_, slot);
    auto error =
        slot.canceled || device_.dead ? SystemCallError::kCanceled : SystemCallError::kSuccess;
    auto latency = device_.ring.latencyFrames();
    slot.busy = false;
    if (error != SystemCallError::kSuccess)
      context.fail(error);
    else {
      context.results().setLatencyFrames(latency);
      context.reply();
    }
    co_return;
  }
  base::rpc::Handled start(StartContext context) override {
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting || device_.running) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    try {
      co_await device_.startStream();
      context.reply();
    } catch (const std::exception &error) {
      base::logError("%s: the speakers did not start: %s.", device_.name.c_str(), error.what());
      device_.shutdown();
      context.fail(SystemCallError::kCanceled);
    }
    co_return;
  }
  base::rpc::Handled stop(StopContext context) override {
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto status = co_await stopDevice();
    if (status == SystemCallError::kSuccess)
      context.reply();
    else
      context.fail(status);
    co_return;
  }
  base::rpc::Handled setVolume(SetVolumeContext context) override {
    auto decibels = context.params().getDecibels();
    if (std::isnan(decibels)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    try {
      co_await device_.setVolume(decibels);
      context.reply();
    } catch (const std::exception &error) {
      base::logError("%s: the speakers' volume was not set: %s.", device_.name.c_str(),
                     error.what());
      context.fail(base::errorOf(error));
    }
    co_return;
  }
  base::rpc::Handled outputs(OutputsContext context) override {
    auto since = context.params().getSince();
    if (since == device_.outputsGeneration) {
      if (waitingOutputs_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waitingOutputs_ = true;
      while (!ended && !device_.dead && since == device_.outputsGeneration) {
        co_await device_.outputsChanged;
      }
      waitingOutputs_ = false;
    }
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto list = context.results().initOutputs(static_cast<unsigned>(device_.outputs.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &output = device_.outputs[index];
      list[index].setIdentifier(output.identifier.c_str());
      list[index].setName(output.name.c_str());
      list[index].setIdentity(output.identity.c_str());
      list[index].setKind(::AudioOutput::OutputKind::BUILT_IN);
      list[index].setVolume(true);
    }
    context.results().setGeneration(device_.outputsGeneration);
    context.reply();
  }
  static void disconnected(void *state) {
    auto &service = *static_cast<AudioService *>(state);
    service.ended = true;
    service.device_.outputsChanged.notify();
    service.device_.executor.spawn(service.cleanup());
  }
  bool ended = false, cleaned = false;

private:
  base::Async<SystemCallError> stopDevice() { co_return co_await device_.release(); }
  base::Task cleanup() {
    auto held = co_await device_.controls.lock();
    if (device_.owner == this)
      co_await stopDevice();
    cleaned = true;
  }
  BoundDevice &device_;
  bool waitingOutputs_ = false;
};

class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}
  base::rpc::Handled connect(ConnectContext context) override {
    base::Channel client = context.paramHandles.client.take();
    if (device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (context.params().getClass() == kInputClass) {
      device_.input.connect(std::move(client));
      context.reply();
      co_return;
    }
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle() && caller->service.cleaned;
    });
    auto caller = std::make_unique<Caller>(device_);
    caller->server =
        std::make_unique<rpc::AudioOutput::Server>(executor_, std::move(client), caller->service);
    caller->server->onEnded(AudioService::disconnected, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }
  base::rpc::Handled detach(DetachContext context) override {
    device_.shutdown();
    context.reply();
    co_return;
  }
  base::rpc::Handled suspend(SuspendContext context) override {
    (void)co_await device_.suspend();
    context.reply();
    co_return;
  }
  base::rpc::Handled resume(ResumeContext context) override {
    executor_.spawn(device_.restart());
    context.reply();
    co_return;
  }

private:
  struct Caller {
    explicit Caller(BoundDevice &device) : service(device) {}
    AudioService service;
    std::unique_ptr<rpc::AudioOutput::Server> server;
  };
  base::Executor &executor_;
  BoundDevice &device_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

class IntelAudio : public rpc::DriverProvider::Service {
public:
  explicit IntelAudio(base::Executor &executor) : executor_(executor) {}

  // What firmware describes of the speakers: the codec's SoundWire address, the link's clock and
  // activity control from its properties, and the amplifiers' calibration.
  base::Async<bool> describe(BoundDevice &device) {
    auto firmware = co_await drivers::openFirmware(executor_);
    require(firmware.valid(), "the ACPI service is not reachable");
    base::rpc::Client transport(executor_, std::move(firmware), rpc::Acpi::kInterfaceId);
    rpc::Acpi::Client acpi(transport);
    transport.start();
    auto query = acpi.pciFunctionRequest();
    auto function = query.initFunction();
    auto requester = device.access.info().device.requester;
    function.setSegment(static_cast<uint16_t>(requester >> 16));
    function.setRequester(static_cast<uint16_t>(requester & 0xffff));
    query.setPin(0);
    auto found = co_await query.send();
    require(found.ok() && found.results().getPath().size(),
            "the controller is not in the ACPI namespace");
    std::string sndw = std::string(found.results().getPath().cStr()) + ".IDA.SNDW";
    device.codecPath = sndw + "." + device.machine->codec;

    auto address = acpi.evaluateRequest();
    auto adr = device.codecPath + "._ADR";
    address.setPath(adr.c_str());
    auto answer = co_await address.send();
    require(answer.ok() && answer.results().getResult().isInteger(),
            "the SoundWire codec has no address");
    auto value = answer.results().getResult().getInteger();
    device.link = (value >> 48) & 0xf;
    device.codecId = value & 0xffffffffffffull;

    auto properties = co_await drivers::readProperties(acpi, sndw);
    auto wanted = "mipi-sdw-link-" + std::to_string(device.link) + "-subproperties";
    std::string linkPath;
    for (auto &[name, path] : properties.children)
      if (name == wanted)
        linkPath = path;
    require(!linkPath.empty(), "the SoundWire link has no properties");
    auto linkProperties = co_await drivers::readProperties(acpi, linkPath);
    auto property = [&](const char *name, uint64_t fallback) {
      auto found = linkProperties.integers.find(name);
      return found == linkProperties.integers.end() ? fallback : found->second;
    };
    // The manager's clock is half the IP clock firmware gives. Only a crystal's of 19.2 MHz or
    // 38.4 MHz runs the bus at 48000 frames a second here.
    auto clock = property("intel-sdw-ip-clock", 0) / 2;
    require(clock == 19200000 || clock == 38400000, "the SoundWire clock is not the crystal's");
    device.clock = static_cast<uint32_t>(clock);
    // ACTMCTL, as Linux's intel_shim_vs_init lays the properties out, with their defaults.
    device.activity = static_cast<uint16_t>(
        1 | (property("intel-sdw-dods", 1) & 1) << 1 | (property("intel-sdw-dodse", 0) & 1) << 2 |
        (property("intel-sdw-doais", 3) & 3) << 3 | (property("intel-sdw-doaise", 1) & 1) << 5 |
        (property("intel-sdw-clss", 0) & 1) << 6 | (property("intel-sdw-clds", 0) & 0x1f) << 7 |
        (property("intel-sdw-dodse2", 0) & 3) << 12 | (property("intel-sdw-doaise2", 0) & 1) << 14 |
        (property("intel-sdw-clde", 0) & 1) << 15);

    auto variable = acpi.variableRequest();
    variable.setName(kCalibrationVariable);
    variable.setVendor(kCalibrationVendor);
    auto calibration = co_await variable.send();
    require(calibration.ok(), "the machine has no speaker calibration");
    auto bytes = calibration.results().getValue();
    device.calibrations.assign(bytes.begin(), bytes.end());
    transport.stop();
    co_return true;
  }

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    auto device = std::make_unique<BoundDevice>(executor_);
    device->name = description.getName().cStr();
    device->registers = context.paramHandles.registers.take();
    device->dma = context.paramHandles.dma.take();
    device->interrupt = context.paramHandles.interrupt.take();
    device->access = context.paramHandles.access.take();
    base::Channel told = context.paramHandles.manager.take();
    base::Channel unused = context.paramHandles.transport.take();
    auto *bound = device.get();
    devices_.push_back(std::move(device));
    try {
      require(bound->registers.valid() && bound->dma.valid() &&
                  description.getDmaSize() >= kDmaSize,
              "no register or DMA allocation");
      auto rounded =
          (description.getRegisterOffset() + description.getRegisterSize() + kPageSize - 1) &
          ~(kPageSize - 1);
      bound->registerMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
      bound->configuration = reinterpret_cast<volatile uint8_t *>(bound->registerMapping.map(
                                 bound->registers, rounded, MemoryPermissions::kReadWrite,
                                 MemoryCache::kStrongUncacheable)) +
                             description.getRegisterOffset();
      auto subsystemVendor = *reinterpret_cast<volatile uint16_t *>(bound->configuration + 0x2c);
      auto subsystem = *reinterpret_cast<volatile uint16_t *>(bound->configuration + 0x2e);
      for (auto &each : kMachines)
        if (each.vendor == subsystemVendor && each.subsystem == subsystem)
          bound->machine = &each;
      if (!bound->machine) {
        base::logInfo("Declining %s: its machine (%04x:%04x) has no speakers this driver knows.",
                      bound->name.c_str(), subsystemVendor, subsystem);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      bound->pci.probe(bound->configuration);
      bound->configureBus();
      co_await describe(*bound);
      base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
      rpc::DeviceManager::Client manager(transport);
      transport.start();
      // BAR 0 holds the controller's registers and BAR 4 the DSP's.
      auto needed = bound->pci.neededRegisters() | 1 | 1u << 4;
      for (unsigned bar = 0; bar < 6; ++bar) {
        if (!(needed & (1u << bar)))
          continue;
        auto request = manager.regionRequest();
        request.setIndex(1 + bar);
        auto response = co_await request.send();
        require(response.ok(), "a register BAR is absent");
        auto offset = response.results().getOffset();
        auto length = (offset + response.results().getSize() + kPageSize - 1) & ~(kPageSize - 1);
        if (!bar)
          bound->mmioSize = response.results().getSize();
        if (bar == 4)
          bound->dspSize = response.results().getSize();
        bound->regions.emplace_back(response.handles.pages.take());
        bound->regionMappings.push_back(base::Vmar::reserve(kCurrentAddressSpace, length));
        bound->bars[bar] = reinterpret_cast<volatile uint8_t *>(bound->regionMappings.back().map(
                               bound->regions.back(), length, MemoryPermissions::kReadWrite,
                               MemoryCache::kStrongUncacheable)) +
                           offset;
      }
      bound->mmio = bound->bars[0];
      require(bound->mmioSize >= 0x1000, "the register BAR is too small");
      require(bound->dspSize >= 0x190000, "the DSP's register BAR is too small");
      bound->interrupt = base::InterruptRef::createMessage(bound->access, bound->messageAddress,
                                                           bound->messageData);
      const char *reason = nullptr;
      if (!bound->pci.programOneVector(bound->bars, bound->messageAddress, bound->messageData,
                                       reason))
        throw std::runtime_error(reason ? reason : "MSI programming failed");
      transport.stop();
      bound->address = description.getDmaAddress();
      bound->dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, kDmaSize);
      bound->pool = reinterpret_cast<uint8_t *>(
          bound->dmaMapping.map(bound->dma, kDmaSize, MemoryPermissions::kReadWrite));
      bound->timer = base::Timer::create();
      co_await bound->initialize();
    } catch (const std::exception &error) {
      base::logWarning("Declining %s: %s.", bound->name.c_str(), error.what());
      bound->shutdown();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bound->input.describe({{48000}, kMinFrames, kMaxFrames});
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<DeviceServer>(executor_, *bound));
    bound->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    bound->providerServer->start();
    executor_.spawn(pump(*bound));
    executor_.spawn(watchdog(*bound));
    executor_.spawn(bringUpAfterBinding(*bound));
    base::logInfo("Took %s: SoundWire link %u, codec %012llx, output stream %u through the DSP, "
                  "stereo S16 at 48000 Hz.",
                  bound->name.c_str(), bound->link, static_cast<unsigned long long>(bound->codecId),
                  bound->streamIndex);
    context.handles.provider = std::move(pair.second);
    context.results().setReset(true);
    if (bound->streamIndex)
      context.results().initPresents(1).set(0, kInputClass);
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, IntelAudio &driver)
      : executor_(executor), driver_(driver) {}
  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  IntelAudio &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::intelaudio

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid())
    return 1;
  desktop::intelaudio::IntelAudio driver(executor);
  desktop::intelaudio::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
