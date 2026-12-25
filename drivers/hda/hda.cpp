/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   High Definition Audio driver
 *   Desktop Drivers
 **********************************************************/
#include <algorithm>
#include <array>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <optional>
#include <pci/pci.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdexcept>
#include <string>
#include <vector>

#include "../audio/input.h"
#include "ring.h"

namespace desktop::hda {
namespace {
constexpr size_t kPageSize = 4096, kSlots = 8;
constexpr uint32_t kMaxFrames = 1024, kMinFrames = 128;
constexpr size_t kPayloadSize = kSlots * kPageSize;
constexpr size_t kBdlOffset = 2 * kPageSize, kPcmOffset = 3 * kPageSize;
// The recording's descriptor list, in the rest of the playback one's page, and its samples.
constexpr size_t kInputBdlOffset = kBdlOffset + kPageSize / 2;
constexpr size_t kInputPcmOffset = kPcmOffset + Ring::kPeriods * kPageSize;
constexpr size_t kDmaSize = kInputPcmOffset + Ring::kPeriods * kPageSize;
constexpr uint16_t kFormat = 0x11; // 48 kHz, stereo, signed 16-bit PCM.
// The 24 MHz wall clock's ticks in one frame of that format.
constexpr uint32_t kTicksPerFrame = 500;
constexpr size_t kGctl = 0x08, kState = 0x0e, kIntctl = 0x20, kWallClock = 0x30;
constexpr size_t kCorbBase = 0x40, kCorbWp = 0x48, kCorbRp = 0x4a;
constexpr size_t kCorbCtl = 0x4c, kCorbStatus = 0x4d, kCorbSize = 0x4e;
constexpr size_t kRirbBase = 0x50, kRirbWp = 0x58, kRirbCount = 0x5a;
constexpr size_t kRirbCtl = 0x5c, kRirbStatus = 0x5d, kRirbSize = 0x5e;
constexpr uint8_t kRun = 2, kStreamStatus = 0x1c;
constexpr uint8_t kDescriptorError = 0x10, kFifoError = 8;
constexpr uint8_t kOutputTag = 1, kInputTag = 2;
// How far a recording's link position may be ahead of what is in memory, as Linux takes AMD's
// controllers to be (AMD_FIFO_SIZE): 32 frames.
constexpr uint32_t kInputFifoBytes = 32 * audio_input::kFrameBytes;
// How long the analog codec stays powered with nothing playing.
constexpr uint64_t kCodecIdleMicroseconds = 10'000'000;
uint64_t now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return uint64_t(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
}
void require(bool condition, const char *reason) {
  if (!condition)
    throw std::runtime_error(reason);
}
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
struct BoundDevice : audio_input::Recorder {
  explicit BoundDevice(base::Executor &executor)
      : executor(executor), controls(executor), idleChanged(executor), pinsChanged(executor),
        resumed(executor), streamStarted(executor), outputsChanged(executor),
        input(executor, *this) {}
  base::Executor &executor;
  base::AsyncMutex controls;
  std::string name;
  pci::Function pci;
  base::Pageset registers, dma, payload;
  base::Vmar registerMapping, dmaMapping, payloadMapping;
  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *configuration = nullptr, *bars[6] = {}, *mmio = nullptr;
  // The kernel's record of the device, through which its message interrupt is allocated and which
  // holds its DMA pool.
  base::Device access;
  base::Interrupt interrupt;
  base::Timer timer, jackTimer, idleTimer;
  uint8_t *pool = nullptr;
  const uint8_t *samples = nullptr;
  uint64_t address = 0, nextLease = 0;
  uint16_t corbEntries = 0, rirbEntries = 0, corbWrite = 0, rirbRead = 0;
  unsigned streamIndex = 0;
  size_t stream = 0;
  uint8_t codec = 0, afg = 0;
  uint32_t codecId = 0, periodBytes = 0, observedClock = 0;
  uint64_t progressedAt = 0;
  struct Route {
    uint8_t pin, dac, selection;
    uint32_t pinCaps, pinAmp, dacAmp;
    uint8_t gain;
    bool headphone, speaker;
    // A headphone jack that says when something is plugged in or out, with an unsolicited response.
    bool announces;
  };
  std::vector<Route> routes;
  // Whether headphonePresent has been read, and whether the codec is routed for it.
  bool jackKnown = false, headphonePresent = false, routed = false;
  // Whether a headphone jack is polled, which one that announces its changes is not unless
  // jackpoll=1 is on the boot line.
  bool jackPolled = false;
  // The analog codec's audio function group is in D0. Once nothing has played since `idleSince`
  // for kCodecIdleMicroseconds it goes to D3 until the next stream is configured; `idleChanged` is
  // told when a stream ends, the codec powers up and the device fails.
  bool powered = true, poweredDownBefore = false;
  uint64_t idleSince = 0;
  base::Waiters idleChanged;
  // An AMD GPU's HDMI codec, and whether it is revision 3 or later, which maps channels one at a
  // time and describes the display in full. Its ports are the display engine's audio endpoints, a
  // pin and the converter wired to it each, with what the display lit there says of itself; `port`
  // is the one a session plays through.
  bool hdmi = false, rev3 = false;
  struct Port {
    uint8_t pin, converter, selection;
    uint32_t pinCaps;
    bool outAmp;
    // Whether a display is there whose description is valid and which takes stereo LPCM at 48 kHz,
    // its name and the manufacturer and product its EDID gives, as EDID orders their bytes.
    bool plays = false;
    std::string monitor;
    uint16_t manufacturer = 0, product = 0;
  };
  std::vector<Port> ports;
  size_t port = 0;
  // A solicited response read from the response ring, and the unsolicited ones read and not yet
  // handled, whose arrival tells pinsChanged.
  std::optional<uint32_t> reply;
  std::deque<uint32_t> unsolicited;
  base::Waiters pinsChanged;
  // Whether the codec has sent an unsolicited response since binding; until it has, its pins are
  // also polled.
  bool heard = false;
  Ring ring;
  std::array<Completion, kSlots> slots;
  void *owner = nullptr;
  bool dead = false, prepared = false, running = false, accepting = false;

  // Between suspend and resume: the control lock is held, a submission waits in `resumed`, and
  // `resumeRunning` says whether playback goes on after waking.
  bool suspended = false, resumeRunning = false;
  std::optional<base::AsyncMutex::Guard> suspendHeld;
  base::Waiters resumed;
  // Told when `running` or a recording starts, and when the device fails. The position timer waits
  // here while neither runs, so an idle device takes no timer wakeups for it.
  base::Waiters streamStarted;
  // What AudioOutput.outputs lists, its generation, and those waiting for it to change, which a
  // failure and a connection ending also wake.
  struct Output {
    std::string identifier, name, identity;
    bool display = false;
    bool operator==(const Output &) const = default;
  };
  std::vector<Output> outputs;
  uint32_t outputsGeneration = 1;
  base::Waiters outputsChanged;
  void publishOutputs(std::vector<Output> now) {
    if (now == outputs)
      return;
    outputs = std::move(now);
    // Zero reads now, so the generation never takes it.
    if (!++outputsGeneration)
      ++outputsGeneration;
    outputsChanged.notify();
  }
  // The analog codec's one output, named for where its routing sends sound.
  void publishAnalog() {
    bool speaker =
        std::any_of(routes.begin(), routes.end(), [](const Route &r) { return r.speaker; });
    auto label = headphonePresent ? "Headphones" : speaker ? "Speakers" : "Line out";
    publishOutputs({{kAnalog, label, "hda:" + name, false}});
  }
  static constexpr const char *kAnalog = "analog";

  // The analog codec's inputs: a pin, the converter that samples it, and the widgets between them,
  // the converter first, each with the connection it takes.
  struct Step {
    uint8_t node, selection;
    std::vector<uint8_t> connections;
    uint32_t caps;
  };
  struct Microphone {
    uint8_t pin;
    uint32_t pinCaps, pinWidget;
    // Built in rather than behind a jack, whose changes it may announce as a headphone jack does,
    // and a line input rather than a microphone.
    bool fixed, line, announces;
    // Whether anything is plugged into the jack, true of an input that cannot tell.
    bool present;
    std::vector<Step> path;
    bool senses() const { return !fixed && (pinCaps & 4); }
  };
  std::vector<Microphone> microphones;
  // The recording: the controller's first input stream, or none with an offset of zero, the input
  // it records and its place in the ring, which `observedClock` and `progressedAt` say of it as
  // they do of playback. `settled` is set once the link is past what its FIFO holds, `soon` when a
  // period waits only for that, and `failing` once it is being given up on.
  struct Recording {
    size_t stream = 0;
    uint8_t pin = 0;
    bool recording = false, settled = false, soon = false, failing = false;
    uint32_t periodBytes = 0, observedClock = 0;
    uint64_t progressedAt = 0;
    Ring ring;
  } capture;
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
  void writeAddress(size_t offset, uint64_t value) {
    write<uint32_t>(offset, static_cast<uint32_t>(value));
    write<uint32_t>(offset + 4, static_cast<uint32_t>(value >> 32));
  }
  base::Async<bool> pause(uint64_t delay) {
    auto clock = base::Timer::create();
    clock.setAfter(std::chrono::microseconds(delay));
    co_return co_await base::Awaitable(executor, clock.handle()) == SystemCallError::kSuccess;
  }
  template <typename T> base::Async<bool> wait(size_t offset, T mask, T expected) {
    auto deadline = now() + 100000;
    while (!dead) {
      if ((read<T>(offset) & mask) == expected)
        co_return true;
      if (now() >= deadline || !co_await pause(100))
        break;
    }
    co_return false;
  }
  void wake(Completion &completion) {
    if (completion.waiter)
      executor.ready(std::exchange(completion.waiter, {}));
  }
  // PCM clients never address DMA. Revoking this pool therefore needs no hardware fence.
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
  // Retain every private DMA allocation and MMIO mapping for the bound device's lifetime,
  // including after failure. Disabling PCI bus mastering bounds a controller that will not stop.
  void shutdown() {
    if (dead)
      return;
    dead = true;
    accepting = running = prepared = false;
    capture.recording = false;
    if (mmio) {
      write<uint32_t>(kIntctl, 0);
      if (stream)
        write<uint8_t>(stream, 0);
      if (capture.stream)
        write<uint8_t>(capture.stream, 0);
      write<uint8_t>(kCorbCtl, 0);
      write<uint8_t>(kRirbCtl, 0);
    }
    if (configuration) {
      auto *command = reinterpret_cast<volatile uint16_t *>(configuration + 4);
      *command = static_cast<uint16_t>(*command & ~uint16_t{4});
      (void)*command;
    }
    retirePayload();
    owner = nullptr;
    timer = {};
    jackTimer = {};
    idleTimer = {};
    interrupt = {};
    for (auto &slot : slots) {
      slot.canceled = true;
      wake(slot);
    }
    streamStarted.notify();
    outputsChanged.notify();
    pinsChanged.notify();
    idleChanged.notify();
    input.shutdown();
  }
  // Reads every response the controller has written since the last read: the codec's reply to the
  // command waiting, or an unsolicited response, kept for watchPins.
  void takeResponses() {
    require(!(read<uint8_t>(kCorbStatus) & 1) && !(read<uint8_t>(kRirbStatus) & 4),
            "HDA command ring reported a DMA error or overrun");
    auto end = static_cast<uint16_t>(read<uint16_t>(kRirbWp) & 0xff);
    require(end < rirbEntries, "HDA response pointer is out of range");
    std::atomic_thread_fence(std::memory_order_acquire);
    while (rirbRead != end) {
      rirbRead = static_cast<uint16_t>((rirbRead + 1) % rirbEntries);
      auto *entry = reinterpret_cast<volatile uint32_t *>(pool + kPageSize) + rirbRead * 2;
      auto result = entry[0], extended = entry[1];
      if ((extended & 0xf) != codec) {
        continue;
      }
      if (extended & 0x10) {
        if (!heard)
          base::logInfo("%s: the codec sends unsolicited responses (%#x)%s.", name.c_str(), result,
                        hdmi ? "; its pins are no longer polled" : "");
        heard = true;
        unsolicited.push_back(result);
        pinsChanged.notify();
      } else {
        reply = result;
      }
    }
  }
  // Only callers holding controls issue verbs. CORB/RIRB DMA works on the AMD controllers too;
  // immediate commands are optional in HDA and are not used. Replies are polled; unsolicited
  // responses interrupt, on a controller whose codec has pins told to send them.
  base::Async<uint32_t> verb(uint8_t node, uint16_t operation, uint16_t value = 0) {
    require(!dead, "HDA device is unavailable");
    uint32_t command =
        uint32_t(codec) << 28 | uint32_t(node) << 20 | uint32_t(operation) << 8 | value;
    reply.reset();
    corbWrite = static_cast<uint16_t>((corbWrite + 1) % corbEntries);
    reinterpret_cast<uint32_t *>(pool)[corbWrite] = command;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write<uint16_t>(kCorbWp, corbWrite);
    auto deadline = now() + 100000;
    do {
      require(!dead, "HDA device disappeared during a codec command");
      takeResponses();
      if (reply) {
        // Clear the response threshold before issuing another command.
        write<uint8_t>(kRirbStatus, 1);
        co_return *std::exchange(reply, std::nullopt);
      }
      require(co_await pause(100), "HDA command timer failed");
    } while (now() < deadline);
    base::logError("%s: codec %u node %#x verb %#x payload %#x timed out (CORB %u/%u, RIRB %u).",
                   name.c_str(), codec, node, operation, value, corbWrite, read<uint16_t>(kCorbRp),
                   read<uint16_t>(kRirbWp));
    throw std::runtime_error("HDA codec command timed out");
  }
  base::Async<uint32_t> parameter(uint8_t node, uint8_t id) {
    co_return co_await verb(node, 0xf00, id);
  }
  base::Async<uint16_t> coefficient(uint8_t node, uint16_t index) {
    co_await verb(node, 0x500, index);
    co_return static_cast<uint16_t>(co_await verb(node, 0xc00));
  }
  base::Async<bool> setCoefficient(uint8_t node, uint16_t index, uint16_t value) {
    co_await verb(node, 0x500, index);
    co_await verb(node, 0x400, value);
    co_return true;
  }
  base::Async<bool> updateCoefficient(uint8_t node, uint16_t index, uint16_t mask, uint16_t bits) {
    auto value = co_await coefficient(node, index);
    co_await setCoefficient(node, index, static_cast<uint16_t>((value & ~mask) | bits));
    co_return true;
  }
  // ALC215's headphone depop sequencer is vendor-specific. See the source references in hda.md.
  // Save the analog controls and restore them after the internal sequencer has finished.
  base::Async<bool> initializeHeadphone() {
    co_await setCoefficient(0x58, 0, 0x1888);
    co_await updateCoefficient(0x20, 0x4a, 0x8000, 0x8000);
    auto amp = co_await coefficient(0x20, 0x38);
    auto digital = co_await coefficient(0x20, 0x0d);
    auto passthrough = co_await coefficient(0x20, 0x36);
    co_await updateCoefficient(0x20, 0x38, 0x10, 0);
    co_await updateCoefficient(0x20, 0x0d, 0x110, 0);
    co_await updateCoefficient(0x20, 0x67, 0xf000, 0x3000);
    co_await verb(0x21, 0x300, 0xb080);
    require(co_await pause(130000), "HDA headphone timer failed");
    co_await updateCoefficient(0x20, 0x36, 0x6000, 0x4000);
    co_await verb(0x21, 0x707, 0);
    require(co_await pause(10000), "HDA headphone timer failed");
    co_await setCoefficient(0x20, 0x67, 0);
    co_await setCoefficient(0x58, 0, 0x7880);
    co_await setCoefficient(0x58, 0x0f, 0xf049);
    co_await updateCoefficient(0x58, 3, 0xf0, 0xc0);
    co_await setCoefficient(0x58, 0, 0xf888);
    uint16_t status = 0;
    for (unsigned attempt = 0; attempt < 21; ++attempt) {
      status = co_await coefficient(0x58, 0);
      if (!(status & 0x8000))
        break;
      require(attempt < 20, "ALC215 headphone depop sequencer timed out");
      require(co_await pause(50000), "HDA headphone timer failed");
    }
    co_await setCoefficient(0x58, 0, status);
    co_await updateCoefficient(0x20, 0x38, 0x10, amp & 0x10);
    co_await updateCoefficient(0x20, 0x0d, 0x110, digital & 0x110);
    co_await updateCoefficient(0x20, 0x36, 0x6000, passthrough & 0x6000);
    require(co_await pause(50000), "HDA headphone timer failed");
    co_await updateCoefficient(0x20, 0x4a, 0x8000, 0);
    co_return true;
  }
  // The analog codec's inputs that can record now, one plugged in ahead of one built in.
  void publishInputs() {
    std::vector<audio_input::Input> now;
    for (auto fixed : {false, true}) {
      for (const auto &each : microphones) {
        if (!each.present || each.fixed != fixed)
          continue;
        char identity[16];
        snprintf(identity, sizeof(identity), ":pin-%x", each.pin);
        auto label = each.line ? "Line in" : each.senses() ? "Headset microphone" : "Microphone";
        now.push_back({identity + 1, label, "hda:" + name + identity});
      }
    }
    input.publish(std::move(now));
  }
  // Reads each input's jack.
  base::Async<bool> senseInputs() {
    for (auto &each : microphones) {
      if (!each.senses())
        continue;
      // A pin whose sense must be triggered is told to measure first.
      if (each.pinCaps & 2)
        co_await verb(each.pin, 0x709, 0);
      each.present = (co_await verb(each.pin, 0xf09) & 0x80000000) != 0;
    }
    publishInputs();
    co_return true;
  }
  // Reads the jacks, publishes the inputs and the output they name, and routes the codec for the
  // headphones' unless the codec is powered down, in which case powerUp routes it.
  base::Async<bool> route() {
    co_await senseInputs();
    bool present = false;
    for (auto &output : routes)
      if (output.headphone && (output.pinCaps & 4))
        present |= (co_await verb(output.pin, 0xf09) & 0x80000000) != 0;
    if (!jackKnown || present != headphonePresent) {
      headphonePresent = present;
      jackKnown = true;
      routed = false;
      base::logInfo("%s: audio routed to %s.", name.c_str(), present ? "headphones" : "speakers");
      publishAnalog();
    }
    if (routed || !powered)
      co_return true;
    if (codecId == 0x10ec0215 && present) {
      // Bring the headphone amplifier up in its low-power mode before enabling the pin.
      co_await verb(0x14, 0x300, 0xb080);
      co_await verb(0x21, 0x300, 0xb080);
      require(co_await pause(2000), "HDA headphone timer failed");
      co_await updateCoefficient(0x57, 4, 7, 1);
      co_await verb(0x21, 0x707, 0x40);
      require(co_await pause(75000), "HDA headphone timer failed");
      co_await verb(0x21, 0x300, 0xb000);
      require(co_await pause(75000), "HDA headphone timer failed");
      co_await updateCoefficient(0x20, 0x4a, 0xc00, 0);
      co_await updateCoefficient(0x57, 4, 7, 4);
    }
    for (auto &output : routes) {
      bool enabled = output.headphone ? present : !present;
      if (output.pinAmp & 0x80000000)
        co_await verb(output.pin, 0x300, enabled ? 0xb000 : 0xb080);
      co_await verb(output.pin, 0x707, enabled ? (output.headphone ? 0xc0 : 0x40) : 0);
    }
    routed = true;
    co_return true;
  }
  // Each route's pin selection, unsolicited response, external amplifier (EAPD) and DAC gain, as
  // binding and powering the codec up set them. A jack that announces its changes tags them with
  // its pin.
  base::Async<bool> configureRoutes() {
    for (auto &output : routes) {
      co_await verb(output.pin, 0x701, output.selection);
      co_await verb(output.pin, 0x708,
                    output.announces ? static_cast<uint16_t>(0x80 | (output.pin & 0x3f)) : 0);
      if (output.pinCaps & 0x10000)
        co_await verb(output.pin, 0x70c, 2);
      if (output.dacAmp)
        co_await verb(output.dac, 0x300, 0xb000 | output.gain);
    }
    for (auto &each : microphones)
      co_await verb(each.pin, 0x708,
                    each.announces ? static_cast<uint16_t>(0x80 | (each.pin & 0x3f)) : 0);
    co_return true;
  }
  // The nodes a widget connects to, in the order its selection numbers them, from short entries or
  // long ones, with a range's written out.
  base::Async<std::vector<uint8_t>> connections(uint8_t node) {
    std::vector<uint8_t> found;
    auto length = co_await parameter(node, 0x0e);
    bool longForm = length & 0x80;
    unsigned entries = length & 0x7f, each = longForm ? 2 : 4, bits = longForm ? 16 : 8;
    uint32_t list = 0;
    for (unsigned index = 0; index < entries; ++index) {
      if (index % each == 0)
        list = co_await verb(node, 0xf02, static_cast<uint16_t>(index));
      auto entry = (list >> (bits * (index % each))) & ((1u << bits) - 1);
      auto range = entry & (1u << (bits - 1));
      auto to = entry & ~(1u << (bits - 1));
      // An analog codec's nodes are numbered below 128.
      if (to > 0x7f)
        co_return std::vector<uint8_t>();
      for (unsigned from = range && !found.empty() ? found.back() + 1u : to; from <= to; ++from)
        found.push_back(static_cast<uint8_t>(from));
    }
    co_return found;
  }
  // The way from `node` to `pin` through mixers and selectors, each widget on it added to `path`.
  base::Async<bool> findPath(uint8_t node, uint8_t pin, std::vector<Step> &path) {
    constexpr size_t kLongest = 4;
    auto caps = co_await parameter(node, 9);
    auto kind = (caps >> 20) & 0xf;
    if (path.size() == kLongest || (!path.empty() && kind != 2 && kind != 3))
      co_return false;
    auto to = co_await connections(node);
    for (size_t index = 0; index < to.size(); ++index) {
      path.push_back({node, static_cast<uint8_t>(index), to, caps});
      if (to[index] == pin || co_await findPath(to[index], pin, path))
        co_return true;
      path.pop_back();
    }
    co_return false;
  }
  // The analog codec's inputs: each microphone or line input firmware says is connected that a
  // converter able to record stereo at 48 kHz reaches.
  base::Async<bool> discoverInputs(unsigned begin, unsigned count) {
    microphones.clear();
    if (!capture.stream)
      co_return true;
    std::vector<uint8_t> converters;
    for (unsigned at = begin; at < begin + count; ++at) {
      auto node = static_cast<uint8_t>(at);
      auto caps = co_await parameter(node, 9);
      if (((caps >> 20) & 0xf) != 1 || !(caps & 1) || (caps & (1 << 9)))
        continue;
      auto from = caps & (1 << 4) ? node : afg;
      auto pcm = co_await parameter(from, 0x0a), formats = co_await parameter(from, 0x0b);
      if ((pcm & (1 << 6)) && (pcm & (1 << 17)) && (formats & 1))
        converters.push_back(node);
    }
    for (unsigned at = begin; at < begin + count; ++at) {
      auto node = static_cast<uint8_t>(at);
      auto caps = co_await parameter(node, 9);
      if (((caps >> 20) & 0xf) != 4 || (caps & (1 << 9)))
        continue;
      auto pinCaps = co_await parameter(node, 0x0c);
      auto config = co_await verb(node, 0xf1c);
      auto kind = (config >> 20) & 0xf;
      if (!(pinCaps & 0x20) || (config >> 30) == 1 || (kind != 0xa && kind != 8))
        continue;
      Microphone found{node, pinCaps, caps, (config >> 30) >= 2, kind == 8, false, true, {}};
      found.announces = found.senses() && (caps & (1 << 7));
      for (auto converter : converters) {
        if (co_await findPath(converter, node, found.path))
          break;
      }
      if (found.path.empty())
        continue;
      std::string way;
      for (const auto &step : found.path) {
        char text[16];
        snprintf(text, sizeof(text), " -> %#x", step.node);
        way.insert(0, text);
      }
      base::logInfo("%s: %s pin %#x%s, %s.", name.c_str(), found.line ? "line input" : "microphone",
                    node, way.c_str(),
                    found.fixed       ? "built in"
                    : found.announces ? "jack announces changes"
                    : found.senses()  ? "jack polled"
                                      : "jack cannot be sensed");
      microphones.push_back(std::move(found));
    }
    co_return true;
  }
  // An input amplifier's setting nearest `decibels` above its zero.
  base::Async<uint8_t> inputGain(uint8_t node, uint32_t caps, int decibels) {
    auto amp = co_await parameter(caps & 8 ? node : afg, 0x0d);
    int offset = amp & 0x7f, steps = (amp >> 8) & 0x7f, quarters = ((amp >> 16) & 0x7f) + 1;
    auto gain = offset + (decibels * 4 + quarters / 2) / quarters;
    co_return static_cast<uint8_t>(std::min(gain, steps));
  }
  // Opens the way from an input's pin to its converter: every amplifier on it at 0 dB but the
  // pin's boost, a mixer's other inputs muted, and the pin's bias on for a microphone. The boost
  // is what makes speech at arm's length loud enough, more of it for an analog microphone.
  base::Async<bool> openInput(const Microphone &each) {
    constexpr uint16_t kSetInput = 0x7000, kMute = 0x80, kSetOutput = 0xb000;
    constexpr int kBuiltInBoost = 10, kJackBoost = 20;
    for (const auto &step : each.path) {
      auto kind = (step.caps >> 20) & 0xf;
      if (kind != 2 && step.connections.size() > 1)
        co_await verb(step.node, 0x701, step.selection);
      if (step.caps & 2) {
        auto gain = co_await inputGain(step.node, step.caps, 0);
        for (size_t index = 0; index < (kind == 1 ? 1 : step.connections.size()); ++index)
          co_await verb(
              step.node, 0x300,
              static_cast<uint16_t>(kSetInput | index << 8 |
                                    (kind == 1 || index == step.selection ? gain : kMute)));
      }
      if (kind != 1 && (step.caps & 4)) {
        auto amp = co_await parameter(step.caps & 8 ? step.node : afg, 0x12);
        co_await verb(step.node, 0x300, static_cast<uint16_t>(kSetOutput | (amp & 0x7f)));
      }
    }
    if (each.pinWidget & 2)
      co_await verb(
          each.pin, 0x300,
          static_cast<uint16_t>(kSetInput | co_await inputGain(each.pin, each.pinWidget,
                                                               each.line    ? 0
                                                               : each.fixed ? kBuiltInBoost
                                                                            : kJackBoost)));
    // The bias voltages a pin can give, in its capabilities, and what selects each: 80%, or half
    // or all of the supply, in the order Linux prefers them.
    uint16_t control = 0x20;
    if (!each.line) {
      auto bias = each.pinCaps >> 8;
      control |= bias & 0x10 ? 4 : bias & 2 ? 1 : bias & 0x20 ? 5 : 0;
    }
    co_await verb(each.pin, 0x707, control);
    co_return true;
  }
  // Puts the analog codec's function group in D3, after Linux's alc225_shutup on the ALC215: the
  // headset jack's pull-down on and, with headphones in, their output muted and then their pin
  // off, with its settling waits; then each routed pin's external amplifier and output off. The
  // jack is still read, and the codec is routed again as it powers up.
  base::Async<bool> powerDown() {
    if (codecId == 0x10ec0215) {
      co_await updateCoefficient(0x20, 0x4a, 0, 3u << 10);
      if (headphonePresent) {
        require(co_await pause(2000), "HDA headphone timer failed");
        co_await verb(0x21, 0x300, 0xb080);
        require(co_await pause(75000), "HDA headphone timer failed");
        co_await verb(0x21, 0x707, 0);
        require(co_await pause(75000), "HDA headphone timer failed");
      }
    }
    for (auto &output : routes) {
      if (output.pinCaps & 0x10000)
        co_await verb(output.pin, 0x70c, 0);
      co_await verb(output.pin, 0x707, 0);
    }
    co_await verb(afg, 0x705, 3);
    powered = false;
    routed = false;
    if (!poweredDownBefore)
      base::logInfo("%s: powered the codec down after %llu s with nothing playing or recording.",
                    name.c_str(),
                    static_cast<unsigned long long>(kCodecIdleMicroseconds / 1000000));
    else
      base::logDebug("%s: powered the codec down.", name.c_str());
    poweredDownBefore = true;
    co_return true;
  }
  // Brings the function group back to D0 and sets the codec up again, as Linux's alc_resume does
  // when a codec wakes from runtime suspend: after its 150 ms wait against pops, the routes, then
  // the routing for the jack, which on the ALC215 brings headphones up through their low-power
  // mode. The headphone depop sequence runs only at binding and waking, as Linux's alc225_init
  // has it.
  base::Async<bool> powerUp() {
    co_await verb(afg, 0x705, 0);
    for (unsigned waited = 0; ((co_await verb(afg, 0xf05)) & 0xf0) != 0; ++waited) {
      require(waited < 100, "HDA codec did not power up");
      require(co_await pause(1000), "HDA power timer failed");
    }
    require(co_await pause(150000), "HDA power timer failed");
    co_await configureRoutes();
    powered = true;
    co_await route();
    base::logDebug("%s: powered the codec up.", name.c_str());
    idleChanged.notify();
    co_return true;
  }
  // An HDMI port's output identifier, which names its pin.
  static std::string portIdentifier(const Port &each) {
    char identifier[16];
    snprintf(identifier, sizeof(identifier), "pin-%x", each.pin);
    return identifier;
  }
  // The HDMI codec's outputs: a display's at each port where one takes sound, named by its
  // monitor and remembered by its EDID's manufacturer and product, as "display:DEL-D070", or where
  // the codec gives neither, by the port.
  void publishHdmi() {
    std::vector<Output> now;
    for (const auto &each : ports) {
      if (!each.plays)
        continue;
      char identity[64];
      if (each.manufacturer) {
        // The PNP code's three letters, five bits each, from the two bytes in EDID's order.
        auto code = static_cast<uint16_t>((each.manufacturer << 8) | (each.manufacturer >> 8));
        snprintf(identity, sizeof(identity), "display:%c%c%c-%04X", '@' + ((code >> 10) & 0x1f),
                 '@' + ((code >> 5) & 0x1f), '@' + (code & 0x1f), each.product);
      } else {
        snprintf(identity, sizeof(identity), "display:%s:%x", name.c_str(), each.pin);
      }
      now.push_back({portIdentifier(each), each.monitor.empty() ? "HDMI display" : each.monitor,
                     identity, true});
    }
    publishOutputs(std::move(now));
  }
  // AMD's codec has no ELD buffer: its vendor verbs give what the display engine's audio endpoint
  // was told of the display (Linux's atihdmi.c, get_eld_ati). Only what an output needs is read:
  // whether the display's LPCM takes two channels at 48 kHz, and on revision 3 its description.
  base::Async<bool> describe(Port &each) {
    constexpr uint16_t kGetSpeakerAllocation = 0xf70, kSetAudioDescriptor = 0x776,
                       kGetAudioDescriptor = 0xf76, kSetSinkInfoIndex = 0x780,
                       kGetSinkInfoData = 0xf81;
    constexpr uint8_t kManufacturer = 0, kProduct = 1, kDescriptionLength = 2,
                      kDescriptionFirst = 5, kDescriptionMost = 18, kLpcm = 1;
    // The descriptor's rates in its second byte, and two channels' own in its fourth.
    constexpr uint32_t kRate48 = 0x0400, kStereoRate48 = 0x04000000;
    each.plays = false;
    each.monitor.clear();
    each.manufacturer = each.product = 0;
    if (!co_await verb(each.pin, kGetSpeakerAllocation))
      co_return false;
    co_await verb(each.pin, kSetAudioDescriptor, kLpcm << 3);
    auto lpcm = co_await verb(each.pin, kGetAudioDescriptor);
    if (!(lpcm & kRate48) && !(lpcm & kStereoRate48))
      co_return false;
    if (rev3) {
      auto sinkInfo = [&](uint8_t index) -> base::Async<uint32_t> {
        co_await verb(each.pin, kSetSinkInfoIndex, index);
        co_return co_await verb(each.pin, kGetSinkInfoData);
      };
      each.manufacturer = static_cast<uint16_t>(co_await sinkInfo(kManufacturer));
      each.product = static_cast<uint16_t>(co_await sinkInfo(kProduct));
      auto length = std::min<uint32_t>(co_await sinkInfo(kDescriptionLength), kDescriptionMost);
      for (uint8_t index = 0; index < length; ++index) {
        auto character =
            static_cast<char>(co_await sinkInfo(static_cast<uint8_t>(kDescriptionFirst + index)));
        if (!character)
          break;
        each.monitor += (character >= 0x20 && character < 0x7f) ? character : '?';
      }
    }
    each.plays = true;
    co_return true;
  }
  // Reads each port's presence and description and lists the outputs anew, logging what changed and
  // `why` it was read.
  base::Async<bool> sensePorts(const char *why) {
    constexpr uint16_t kExecutePinSense = 0x709, kGetPinSense = 0xf09;
    constexpr uint32_t kPresent = 0x80000000, kDescriptionValid = 0x40000000;
    for (auto &each : ports) {
      // A pin whose sense must be triggered is told to measure first.
      if (each.pinCaps & 2)
        co_await verb(each.pin, kExecutePinSense, 0);
      auto sense = co_await verb(each.pin, kGetPinSense);
      auto played = each.plays;
      auto monitor = each.monitor;
      if ((sense & kPresent) && (sense & kDescriptionValid))
        co_await describe(each);
      else
        each.plays = false;
      if (each.plays != played || each.monitor != monitor) {
        if (each.plays)
          base::logInfo("%s: pin %#x plays to %s (%s).", name.c_str(), each.pin,
                        each.monitor.empty() ? "a display" : each.monitor.c_str(), why);
        else
          base::logInfo("%s: pin %#x has no display that takes sound (sense %#x, %s).",
                        name.c_str(), each.pin, sense, why);
      }
    }
    publishHdmi();
    co_return true;
  }
  // The ports of an AMD GPU's HDMI codec: each digital output pin able to carry HDMI or
  // DisplayPort that firmware says is connected, and the converter it takes, which on AMD's codec
  // is the node before it. Each is set up as Linux's hdmi_init_pin and atihdmi_init do, with its
  // unsolicited responses on and tagged with the pin.
  base::Async<bool> discoverHdmi(unsigned begin, unsigned count) {
    constexpr uint16_t kSetDownmixInfo = 0x772, kSetMultichannelMode = 0x789,
                       kSetUnsolicited = 0x708;
    constexpr uint16_t kSingleChannels = 1;
    for (unsigned node = begin; node < begin + count; ++node) {
      auto caps = co_await parameter(static_cast<uint8_t>(node), 9);
      if (caps & (1 << 10))
        co_await verb(static_cast<uint8_t>(node), 0x705, 0);
      if (((caps >> 20) & 0xf) != 4 || !(caps & (1 << 9)))
        continue;
      auto pinCaps = co_await parameter(static_cast<uint8_t>(node), 0x0c);
      auto config = co_await verb(static_cast<uint8_t>(node), 0xf1c);
      if (!(pinCaps & 0x10) || !(pinCaps & ((1u << 7) | (1u << 24))) || (config >> 30) == 1)
        continue;
      auto connections = co_await parameter(static_cast<uint8_t>(node), 0x0e);
      if ((connections & 0x80) || !(connections & 0x7f))
        continue;
      auto list = co_await verb(static_cast<uint8_t>(node), 0xf02, 0);
      auto entries = std::min<uint32_t>(connections & 0x7f, 4);
      uint8_t selection = 0;
      for (uint8_t index = 0; index < entries; ++index)
        if (static_cast<uint8_t>(list >> (index * 8)) == node - 1)
          selection = index;
      auto converter = static_cast<uint8_t>(list >> (selection * 8));
      ports.push_back({static_cast<uint8_t>(node), converter, selection, pinCaps, (caps & 4) != 0});
    }
    require(!ports.empty(), "HDMI codec has no output port");
    for (auto &each : ports) {
      if (each.outAmp)
        co_await verb(each.pin, 0x300, 0xb000);
      co_await verb(each.pin, 0x707, 0x40);
      co_await verb(each.pin, 0x701, each.selection);
      co_await verb(each.pin, kSetDownmixInfo, 0);
      if (rev3)
        co_await verb(each.pin, kSetMultichannelMode, kSingleChannels);
      co_await verb(each.pin, kSetUnsolicited, static_cast<uint16_t>(0x80 | (each.pin & 0x3f)));
      base::logInfo("%s: HDMI pin %#x -> converter %#x.", name.c_str(), each.pin, each.converter);
    }
    co_await sensePorts("at discovery");
    co_return true;
  }
  // What a session sets up on the port it plays through, as Linux's HDMI codec driver prepares a
  // stream there: the converter's digital output on for PCM, two channels to the first two slots
  // and none to the rest, the InfoFrame's channel allocation for front left and right, AMD's
  // ramp and no high bit rate, then the format and stream.
  base::Async<bool> configurePort(Port &each) {
    constexpr uint16_t kGetDigital = 0xf0d, kSetDigital = 0x70d, kSetChannelCount = 0x72d,
                       kSetChannelAllocation = 0x771, kSetRampRate = 0x770, kGetHbrControl = 0xf7c,
                       kSetHbrControl = 0x77c;
    constexpr uint16_t kRampRate = 180;
    constexpr uint32_t kDigitalEnable = 0x01, kNonAudio = 0x20, kHbrCapable = 0x01,
                       kHbrEnable = 0x10;
    auto digital = co_await verb(each.converter, kGetDigital) & 0xff;
    co_await verb(each.converter, kSetDigital,
                  static_cast<uint16_t>((digital & ~kNonAudio) | kDigitalEnable));
    co_await verb(each.converter, kSetChannelCount, 1);
    // Each slot's verb: the even slots' from 0x777, the odd slots' from 0x785, setting the slot's
    // channel in the high nibble with the low bit enabling it. Before revision 3 slots go in
    // pairs, the even slot's verb carrying both.
    for (unsigned slot = 0; slot < 8; ++slot) {
      if (!rev3 && (slot % 2))
        continue;
      auto setting = slot < 2 ? static_cast<uint16_t>((slot << 4) | 1) : uint16_t{0};
      co_await verb(each.pin, static_cast<uint16_t>(0x777 + slot / 2 + (slot % 2) * 0xe), setting);
    }
    co_await verb(each.pin, kSetChannelAllocation, 0);
    if (rev3)
      co_await verb(each.converter, kSetRampRate, kRampRate);
    auto hbr = co_await verb(each.pin, kGetHbrControl);
    if ((hbr & kHbrCapable) && (hbr & kHbrEnable))
      co_await verb(each.pin, kSetHbrControl, static_cast<uint16_t>(hbr & ~kHbrEnable & 0xff));
    co_await verb(each.converter, 0x200, kFormat);
    co_await verb(each.converter, 0x706, 0x10); // Tag 1, channels 0 and 1.
    co_return true;
  }
  base::Async<bool> discover() {
    routes.clear();
    ports.clear();
    jackKnown = false;
    auto mask = read<uint16_t>(kState);
    bool found = false;
    for (codec = 0; codec < 15 && !found; ++codec) {
      if (!(mask & (1u << codec)))
        continue;
      codecId = co_await parameter(0, 0);
      auto groups = co_await parameter(0, 4);
      unsigned begin = (groups >> 16) & 0xff, count = groups & 0xff;
      require(begin + count <= 128, "HDA function-group range is invalid");
      for (unsigned node = begin; node < begin + count; ++node)
        if ((co_await parameter(node, 5) & 0xff) == 1) {
          afg = static_cast<uint8_t>(node);
          found = true;
          break;
        }
    }
    if (!found) {
      char reason[80];
      snprintf(reason, sizeof(reason), "HDA controller has no audio function group (codecs %#x)",
               mask);
      throw std::runtime_error(reason);
    }
    --codec;
    // The laptop's analog codec, QEMU's codec and AMD GPUs' HDMI codec are supported. Another
    // codec's routing is not assumed simply because it also has an audio function group.
    base::logInfo("%s: discovered codec %#x at address %u, audio function group %#x.", name.c_str(),
                  codecId, codec, afg);
    hdmi = codecId == 0x1002aa01;
    if (hdmi) {
      // The revision ID, in bits 15:8 of the root's revision parameter.
      rev3 = ((co_await parameter(0, 2)) & 0xff00) >= 0x0300;
      co_await verb(afg, 0x705, 0);
      auto nodes = co_await parameter(afg, 4);
      unsigned begin = (nodes >> 16) & 0xff, count = nodes & 0xff;
      require(begin + count <= 128, "HDA widget range is invalid");
      co_await discoverHdmi(begin, count);
      co_return true;
    }
    // QEMU's codecs: output alone, with a line input, and with a microphone.
    require(codecId == 0x10ec0215 || codecId == 0x1af40012 || codecId == 0x1af40022 ||
                codecId == 0x1af40032,
            "HDA codec is not a supported analog or HDMI codec");
    auto subsystem = co_await verb(afg, 0xf20);
    if (codecId == 0x10ec0215)
      require(subsystem == 0x103c8585,
              "ALC215 board routing has not been validated for this subsystem");
    co_await verb(afg, 0x705, 0);
    auto nodes = co_await parameter(afg, 4);
    unsigned begin = (nodes >> 16) & 0xff, count = nodes & 0xff;
    require(begin + count <= 128, "HDA widget range is invalid");
    powered = true;
    routed = false;
    for (unsigned node = begin; node < begin + count; ++node) {
      auto caps = co_await parameter(node, 9);
      if (caps & (1 << 10))
        co_await verb(node, 0x705, 0);
      if (((caps >> 20) & 0xf) != 4 || (caps & (1 << 9)))
        continue;
      auto pinCaps = co_await parameter(node, 0x0c);
      auto config = co_await verb(node, 0xf1c);
      auto kind = (config >> 20) & 0xf;
      if (!(pinCaps & 0x10) || (config >> 30) == 1 || (kind != 0 && kind != 1 && kind != 2))
        continue;
      auto connections = co_await parameter(node, 0x0e);
      // This initial driver handles direct, short-form pin-to-DAC paths. Reject a path through
      // a mixer or selector rather than silently programming the wrong amplifier.
      if ((connections & 0x80) || !(connections & 0x7f) || (connections & 0x7f) > 4)
        continue;
      auto list = co_await verb(node, 0xf02, 0);
      for (unsigned selection = 0; selection < (connections & 0x7f); ++selection) {
        auto dac = static_cast<uint8_t>(list >> (selection * 8));
        if (codecId == 0x10ec0215 && kind == 2 && dac != 3)
          continue;
        if (!dac || (dac & 0x80) || dac < begin || dac >= begin + count)
          continue;
        auto dacCaps = co_await parameter(dac, 9);
        if (((dacCaps >> 20) & 0xf) != 0 || !(dacCaps & 1) || (dacCaps & (1 << 9)))
          continue;
        auto pcm = co_await parameter(dacCaps & (1 << 4) ? dac : afg, 0x0a);
        auto formats = co_await parameter(dacCaps & (1 << 4) ? dac : afg, 0x0b);
        if (!(pcm & (1 << 6)) || !(pcm & (1 << 17)) || !(formats & 1))
          continue;
        auto amp = dacCaps & 4 ? co_await parameter(dacCaps & 8 ? dac : afg, 0x12) : 0;
        auto pinAmp = caps & 4 ? co_await parameter(caps & 8 ? node : afg, 0x12) : 0;
        auto gain = static_cast<uint8_t>(std::min(amp & 0x7f, (amp >> 8) & 0x7f));
        // Bit 7 of the widget's capabilities: it can send unsolicited responses.
        bool announces = kind == 2 && (pinCaps & 4) && (caps & (1 << 7));
        routes.push_back({static_cast<uint8_t>(node), dac, static_cast<uint8_t>(selection), pinCaps,
                          pinAmp, amp, gain, kind == 2, kind == 1, announces});
        break;
      }
    }
    require(!routes.empty(), "HDA codec has no supported 48 kHz stereo output path");
    if (codecId == 0x10ec0215) {
      require(std::any_of(routes.begin(), routes.end(),
                          [](const Route &r) { return r.pin == 0x14 && r.dac == 2; }) &&
                  std::any_of(routes.begin(), routes.end(),
                              [](const Route &r) { return r.pin == 0x21 && r.dac == 3; }),
              "ALC215 speaker/headphone topology does not match this laptop");
    }
    co_await discoverInputs(begin, count);
    co_await configureRoutes();
    for (auto &output : routes) {
      base::logInfo("%s: codec %#x subsystem %#x, %s pin %#x -> DAC %#x (gain %u%s).", name.c_str(),
                    codecId, subsystem, output.headphone ? "headphone" : "speaker", output.pin,
                    output.dac, output.gain,
                    output.announces            ? ", jack announces changes"
                    : (output.pinCaps & 4) != 0 ? ", jack polled"
                                                : "");
    }
    auto poll = base::commandLineOption("jackpoll") == "1";
    jackPolled = std::any_of(routes.begin(), routes.end(),
                             [poll](const Route &r) {
                               return r.headphone && (r.pinCaps & 4) && (!r.announces || poll);
                             }) ||
                 std::any_of(microphones.begin(), microphones.end(), [poll](const Microphone &m) {
                   return m.senses() && (!m.announces || poll);
                 });
    // Enable EAPD and establish the DAC paths before the vendor amplifier settling sequence.
    if (codecId == 0x10ec0215)
      co_await initializeHeadphone();
    co_await route();
    co_return true;
  }
  base::Async<bool> initialize() {
    write<uint32_t>(kIntctl, 0);
    write<uint8_t>(kCorbCtl, 0);
    write<uint8_t>(kRirbCtl, 0);
    write<uint32_t>(kGctl, 0);
    require(co_await wait<uint32_t>(kGctl, 1, 0), "HDA controller did not enter reset");
    require(co_await pause(1000), "HDA reset timer failed");
    write<uint32_t>(kGctl, 1);
    require(co_await wait<uint32_t>(kGctl, 1, 1), "HDA controller did not leave reset");
    // Unsolicited responses taken into the response ring, as Linux's azx_init_chip has them;
    // otherwise the controller drops them. Only an HDMI codec's pins and a headphone jack able to
    // are told to send any.
    constexpr uint32_t kAcceptUnsolicited = 1u << 8;
    write<uint32_t>(kGctl, read<uint32_t>(kGctl) | kAcceptUnsolicited);
    // Codecs ask for an address within 521 us of the link leaving reset. One just given power
    // again may be slower, so give it up to 100 ms before discovery finds no codec.
    require(co_await pause(1000), "HDA codec discovery timer failed");
    for (unsigned waited = 0; !(read<uint16_t>(kState) & 0x7fff) && waited < 100; ++waited)
      require(co_await pause(1000), "HDA codec discovery timer failed");
    auto caps = read<uint16_t>(0);
    require((caps >> 12) & 0xf, "HDA controller has no output stream");
    require((caps & 1) || address + kDmaSize <= uint64_t{1} << 32,
            "HDA controller cannot address its DMA allocation");
    streamIndex = (caps >> 8) & 0xf;
    stream = 0x80 + streamIndex * 0x20;
    // The input streams come first.
    capture.stream = streamIndex ? 0x80 : 0;
    // Leave the optional position-buffer engine disabled; use the link position register.
    writeAddress(0x70, 0);
    memset(pool, 0, kDmaSize);
    auto setSize = [&](size_t offset) -> uint16_t {
      auto capability = read<uint8_t>(offset);
      uint8_t selected = capability & 0x40 ? 2 : capability & 0x20 ? 1 : 0;
      require(capability & (0x10 << selected), "HDA command ring size is unsupported");
      write<uint8_t>(offset, selected);
      return selected == 2 ? 256 : selected == 1 ? 16 : 2;
    };
    corbEntries = setSize(kCorbSize);
    rirbEntries = setSize(kRirbSize);
    writeAddress(kCorbBase, address);
    writeAddress(kRirbBase, address + kPageSize);
    // Both rings start again from entry zero, and so must the driver's places in them: on a
    // resume they still hold where the last commands left them, and reading the zeroed response
    // ring from there takes each empty entry for a reply of zero from codec 0.
    corbWrite = 0;
    rirbRead = 0;
    write<uint16_t>(kCorbWp, 0);
    write<uint16_t>(kCorbRp, 0x8000);
    // Reset the read pointer, then clear the reset bit before publishing commands.
    require(co_await pause(1000), "HDA CORB reset timer failed");
    write<uint16_t>(kCorbRp, 0);
    require(co_await wait<uint16_t>(kCorbRp, 0x80ff, 0), "HDA CORB pointer did not reset");
    write<uint16_t>(kRirbWp, 0x8000);
    write<uint16_t>(kRirbCount, 1);
    write<uint8_t>(kCorbStatus, 1);
    write<uint8_t>(kRirbStatus, 5);
    write<uint8_t>(kRirbCtl, 3);
    write<uint8_t>(kCorbCtl, 2);
    co_await discover();
    // Unsolicited responses, an HDMI codec's saying a display came or went and a headphone jack's
    // that it changed, interrupt as the controller's own.
    write<uint32_t>(kIntctl, uint32_t{1} << 31 | (announces() ? uint32_t{1} << 30 : 0) |
                                 uint32_t{1} << streamIndex | (capture.stream ? 1 : 0));
    co_return true;
  }
  // Whether any pin sends unsolicited responses.
  bool announces() const {
    return hdmi ||
           std::any_of(routes.begin(), routes.end(), [](const Route &r) { return r.announces; }) ||
           std::any_of(microphones.begin(), microphones.end(),
                       [](const Microphone &m) { return m.announces; });
  }

  // AMD's controller needs coherent DMA snooping for write-back cached rings and samples, and
  // Intel's has its traffic class selected; both in configuration space past the header, which
  // PciBus does not restore after a suspend. An AMD GPU's HDMI controller snoops already and has
  // no traffic class to select, as Linux's AZX_DCAPS_PRESET_ATI_HDMI says.
  void configureBus() {
    auto vendor = *reinterpret_cast<volatile uint16_t *>(configuration);
    if (vendor == 0x1022) {
      configuration[0x42] = static_cast<uint8_t>((configuration[0x42] & ~7) | 2);
    } else if (vendor == 0x8086) {
      // Intel's traffic class selection is in the low three bits of TCSEL.
      configuration[0x44] = static_cast<uint8_t>(configuration[0x44] & ~7);
    }
  }

  // Stops playback and recording where they are, holding every control until resume. A recording
  // goes on after waking as if no time had passed. The playback periods queued are
  // dropped, a gap of at most the queue's length, and their submissions complete as played, so
  // the producer carries on after waking rather than seeing playback fail.
  base::Async<bool> suspend() {
    suspendHeld.emplace(co_await controls.lock());
    suspended = true;
    resumeRunning = running;
    if (dead) {
      co_return true;
    }

    if (running) {
      (void)progress();
      running = false;
      write<uint8_t>(stream, 0);
      (void)co_await wait<uint8_t>(stream, kRun, 0);
    }
    if (capture.recording) {
      write<uint8_t>(capture.stream, 0);
      (void)co_await wait<uint8_t>(capture.stream, kRun, 0);
    }

    for (auto &slot : slots) {
      if (slot.busy && !slot.done) {
        slot.done = true;
        wake(slot);
      }
    }

    write<uint32_t>(kIntctl, 0);
    write<uint8_t>(kCorbCtl, 0);
    write<uint8_t>(kRirbCtl, 0);
    co_return true;
  }

  // Waking reset the controller and the codec. Both are set up as bind did, the stream as its
  // owner configured it, and playback started again with an empty ring if it was playing.
  base::Async<bool> resume() {
    auto started = dead;
    if (!dead) {
      try {
        configureBus();
        const char *reason = nullptr;
        if (!pci.programOneVector(bars, messageAddress, messageData, reason)) {
          throw std::runtime_error(reason ? reason : "HDA MSI programming failed");
        }
        co_await initialize();
        if (prepared) {
          co_await configureStream(periodBytes / 4);
        }
        if (resumeRunning) {
          observedClock = read<uint32_t>(kWallClock);
          progressedAt = now();
          running = true;
          streamStarted.notify();
          write<uint8_t>(stream, 0x1c | kRun);
          require(co_await wait<uint8_t>(stream, kRun, kRun), "HDA stream did not start");
        }
        if (capture.recording)
          co_await startInput();
        started = true;
        idleSince = now();
        idleChanged.notify();
      } catch (const std::exception &error) {
        base::logError("%s: did not start again after waking: %s.", name.c_str(), error.what());
        shutdown();
      }
    }

    suspended = false;
    suspendHeld.reset();
    resumed.notify();
    co_return started;
  }
  // Resets the stream at `offset` and gives it a ring of periods of `bytes`: its descriptors at
  // `descriptors` and its samples, silent, at `pcm`, a page to a period.
  base::Async<bool> layOut(size_t offset, uint8_t tag, size_t descriptors, size_t pcm,
                           uint32_t bytes) {
    write<uint8_t>(offset, 0);
    require(co_await wait<uint8_t>(offset, kRun, 0), "HDA stream did not stop");
    write<uint8_t>(offset, 1);
    require(co_await wait<uint8_t>(offset, 1, 1), "HDA stream did not enter reset");
    write<uint8_t>(offset, 0);
    require(co_await wait<uint8_t>(offset, 1, 0), "HDA stream did not leave reset");
    memset(pool + pcm, 0, Ring::kPeriods * kPageSize);
    auto *bdl = reinterpret_cast<Descriptor *>(pool + descriptors);
    for (unsigned index = 0; index < Ring::kPeriods; ++index)
      bdl[index] = {address + pcm + index * kPageSize, bytes, 1};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    writeAddress(offset + 0x18, address + descriptors);
    write<uint32_t>(offset + 8, bytes * Ring::kPeriods);
    write<uint16_t>(offset + 0x0c, Ring::kPeriods - 1);
    write<uint16_t>(offset + 0x12, kFormat);
    write<uint8_t>(offset + 2, static_cast<uint8_t>(tag << 4));
    write<uint8_t>(offset + 3, kStreamStatus);
    write<uint8_t>(offset, 0x1c); // Completion, FIFO and descriptor error interrupts.
    co_return true;
  }
  base::Async<bool> configureStream(uint32_t frames) {
    periodBytes = frames * 4;
    ring.reset(periodBytes);
    co_await layOut(stream, kOutputTag, kBdlOffset, kPcmOffset, periodBytes);
    if (hdmi) {
      co_await configurePort(ports.at(port));
    }
    for (auto &output : routes) {
      co_await verb(output.dac, 0x200, kFormat);
      co_await verb(output.dac, 0x706, 0x10); // Tag 1, channels 0 and 1.
    }
    co_return true;
  }
  // Sets the recording's stream, its input's way through the codec and its converter up, and starts
  // it. The caller holds controls, here and in stopInput.
  base::Async<bool> startInput() {
    auto found = std::find_if(microphones.begin(), microphones.end(),
                              [this](const Microphone &each) { return each.pin == capture.pin; });
    require(found != microphones.end(), "HDA input is gone");
    co_await layOut(capture.stream, kInputTag, kInputBdlOffset, kInputPcmOffset,
                    capture.periodBytes);
    co_await openInput(*found);
    auto converter = found->path.front().node;
    co_await verb(converter, 0x200, kFormat);
    co_await verb(converter, 0x706, kInputTag << 4); // Channels 0 and 1.
    capture.ring.reset(capture.periodBytes);
    capture.settled = capture.soon = capture.failing = false;
    capture.observedClock = read<uint32_t>(kWallClock);
    capture.progressedAt = now();
    capture.recording = true;
    streamStarted.notify();
    write<uint8_t>(capture.stream, 0x1c | kRun);
    require(co_await wait<uint8_t>(capture.stream, kRun, kRun), "HDA input stream did not start");
    co_return true;
  }
  base::Async<bool> stopInput() {
    capture.recording = false;
    write<uint8_t>(capture.stream, 0);
    require(co_await wait<uint8_t>(capture.stream, kRun, 0), "HDA input stream did not stop");
    for (const auto &each : microphones) {
      if (each.pin != capture.pin)
        continue;
      co_await verb(each.path.front().node, 0x706, 0);
      co_await verb(each.pin, 0x707, 0);
    }
    idleSince = now();
    idleChanged.notify();
    co_return true;
  }
  base::Async<SystemCallError> startRecording(const std::string &identifier, uint32_t,
                                              uint32_t frames) override {
    auto held = co_await controls.lock();
    if (dead)
      co_return SystemCallError::kCanceled;
    capture.pin = static_cast<uint8_t>(strtoul(identifier.c_str() + strlen("pin-"), nullptr, 16));
    capture.periodBytes = frames * audio_input::kFrameBytes;
    try {
      if (!powered)
        co_await powerUp();
      co_await startInput();
    } catch (const std::exception &error) {
      base::logError("%s: recording did not start: %s.", name.c_str(), error.what());
      shutdown();
      co_return SystemCallError::kNotReady;
    }
    co_return SystemCallError::kSuccess;
  }
  base::Async<bool> stopRecording() override {
    auto held = co_await controls.lock();
    if (dead || !capture.recording)
      co_return true;
    try {
      co_await stopInput();
    } catch (const std::exception &error) {
      base::logError("%s: recording did not stop: %s.", name.c_str(), error.what());
      shutdown();
    }
    co_return true;
  }
  // Ends a recording that failed, leaving playback alone.
  base::Task abandonInput() {
    auto held = co_await controls.lock();
    if (dead || !capture.recording || !capture.failing)
      co_return;
    try {
      co_await stopInput();
    } catch (const std::exception &error) {
      base::logError("%s: recording did not stop: %s.", name.c_str(), error.what());
      shutdown();
    }
    input.ended(SystemCallError::kTimedOut);
  }
  // Hands over the periods recorded since the last look, from where progress is called and as it
  // counts wraps. A period counts once the link is past it by what its FIFO may still hold.
  void collectInput() {
    if (!capture.recording || capture.failing || suspended || dead)
      return;
    auto fail = [this](const char *what, uint32_t value) {
      base::logError("%s: recording failed: %s (%#x).", name.c_str(), what, value);
      capture.failing = true;
      executor.spawn(abandonInput());
    };
    auto status = read<uint8_t>(capture.stream + 3);
    if (status & kDescriptorError)
      return fail("the HDA stream failed", status);
    if (status & kFifoError)
      base::logDebug("%s: the HDA input stream overran.", name.c_str());
    auto clock = read<uint32_t>(kWallClock);
    auto elapsed = static_cast<uint32_t>(clock - capture.observedClock);
    auto length = capture.periodBytes * Ring::kPeriods;
    auto position = read<uint32_t>(capture.stream + 4);
    if (position > length)
      return fail("its link position is outside its ring", position);
    position %= length;
    if (!capture.settled && position < kInputFifoBytes)
      position = 0;
    else {
      capture.settled = true;
      position = (position + length - kInputFifoBytes) % length;
    }
    std::array<unsigned, Ring::kPeriods> periods;
    uint64_t count = 0;
    capture.ring.advance(position, uint64_t{elapsed} / kTicksPerFrame * 4,
                         [&](unsigned index, int) { periods[count++ % periods.size()] = index; });
    capture.observedClock = clock;
    auto at = now();
    std::atomic_thread_fence(std::memory_order_acquire);
    // The link may be writing the oldest of a whole ring again, so that one is lost with those
    // before it.
    auto lost = count > Ring::kPeriods - 1 ? count - (Ring::kPeriods - 1) : 0;
    if (lost)
      base::logWarning("%s: %llu recorded periods were lost.", name.c_str(),
                       static_cast<unsigned long long>(lost));
    for (auto each = lost; each < count; ++each) {
      auto begin = (capture.ring.completed() - (count - each)) * capture.periodBytes;
      auto age = (capture.ring.total() + kInputFifoBytes - begin) / 4 * 1000000 / 48000;
      input.deliver(pool + kInputPcmOffset + periods[each % periods.size()] * kPageSize, at - age,
                    each == lost ? lost * capture.periodBytes / 4 : 0);
    }
    if (count)
      capture.progressedAt = at;
    capture.soon =
        capture.ring.total() % capture.periodBytes >= capture.periodBytes - kInputFifoBytes;
    if (at - capture.progressedAt >= 500000)
      fail("its link position stopped advancing", position);
  }
  // Called from both the interrupt pump and timer on the single executor. The wall clock counts
  // the wraps a late observation cannot see in the position.
  bool progress() {
    if (!running || dead)
      return !dead;
    auto status = read<uint8_t>(stream + 3);
    if (status & (kDescriptorError | kFifoError)) {
      base::logError("%s: the HDA stream failed (status %#x).", name.c_str(), status);
      shutdown();
      return false;
    }
    auto clock = read<uint32_t>(kWallClock);
    auto elapsed = static_cast<uint32_t>(clock - observedClock);
    if (elapsed >= periodBytes / 4 * Ring::kPeriods * kTicksPerFrame / 2)
      base::logWarning("%s: %u ms passed between position reads; playback may have skipped.",
                       name.c_str(), elapsed / 24000);
    auto position = read<uint32_t>(stream + 4);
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
      base::logError("%s: HDA link position %#x is outside its playback ring.", name.c_str(),
                     position);
      shutdown();
      return false;
    }
    observedClock = clock;
    if (moved)
      progressedAt = now();
    if (now() - progressedAt >= 500000) {
      base::logError("%s: HDA link position stopped advancing at %#x.", name.c_str(), position);
      shutdown();
      return false;
    }
    return true;
  }
  base::Async<SystemCallError> release() {
    accepting = false;
    running = false;
    write<uint8_t>(stream, 0);
    if (!co_await wait<uint8_t>(stream, kRun, 0)) {
      base::logError("%s: HDA stream failed to stop.", name.c_str());
      shutdown();
      co_return SystemCallError::kCanceled;
    }
    for (auto &output : routes)
      co_await verb(output.dac, 0x706, 0);
    if (hdmi && port < ports.size())
      co_await verb(ports[port].converter, 0x706, 0);
    for (auto &slot : slots) {
      if (slot.busy && !slot.done) {
        slot.canceled = true;
        wake(slot);
      }
    }
    retirePayload();
    prepared = false;
    owner = nullptr;
    idleSince = now();
    idleChanged.notify();
    co_return SystemCallError::kSuccess;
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
    if (!device.progress())
      co_return;
    device.collectInput();
    device.write<uint8_t>(device.stream + 3, kStreamStatus);
    if (device.capture.stream)
      device.write<uint8_t>(device.capture.stream + 3, kStreamStatus);
    // The wait in watchdog moves with the timer.
    if (device.capture.recording && device.capture.soon)
      device.timer.setAfter(std::chrono::microseconds(1000));
    // A response arrived: a command's reply, which its verb takes too, or an unsolicited one.
    if (device.read<uint8_t>(kRirbStatus) & 1) {
      device.write<uint8_t>(kRirbStatus, 1);
      try {
        device.takeResponses();
      } catch (const std::exception &error) {
        base::logError("%s: %s.", device.name.c_str(), error.what());
        device.shutdown();
        co_return;
      }
    }
    device.interrupt.acknowledge();
  }
}
base::Task watchdog(BoundDevice &device) {
  while (!device.dead) {
    auto recording = device.capture.recording && !device.suspended;
    if (!device.running && !recording) {
      co_await device.streamStarted;
      continue;
    }
    // Also collect positions if a device coalesces or loses completion interrupts.
    auto bytes = std::min(device.running ? device.periodBytes : UINT32_MAX,
                          recording ? device.capture.periodBytes : UINT32_MAX);
    auto delay = std::clamp<uint32_t>(bytes * 1000000ull / 4 / 48000 / 2, 1000, 10000);
    if (recording && device.capture.soon)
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
// A jack that does not announce its changes is read every 100 ms.
base::Task watchJack(BoundDevice &device) {
  try {
    while (!device.dead) {
      device.jackTimer.setAfter(std::chrono::microseconds(100000));
      auto status = co_await base::Awaitable(device.executor, device.jackTimer.handle());
      if (device.dead)
        co_return;
      require(status == SystemCallError::kSuccess, "HDA jack timer failed");
      auto held = co_await device.controls.lock();
      if (!device.dead)
        co_await device.route();
    }
  } catch (const std::exception &error) {
    base::logError("%s: reading its jacks failed: %s.", device.name.c_str(), error.what());
    device.shutdown();
  }
}
// An HDMI codec's unsolicited responses say a port's display, or what it was told of it, changed:
// every port is read again. The analog codec's say a jack changed, and the jack is read again.
base::Task watchPins(BoundDevice &device) {
  try {
    while (!device.dead) {
      if (device.unsolicited.empty()) {
        co_await device.pinsChanged;
        continue;
      }
      for (auto response : std::exchange(device.unsolicited, {}))
        base::logDebug("%s: unsolicited response %#x.", device.name.c_str(), response);
      auto held = co_await device.controls.lock();
      if (device.dead)
        continue;
      if (device.hdmi)
        co_await device.sensePorts("an unsolicited response");
      else
        co_await device.route();
    }
  } catch (const std::exception &error) {
    base::logError("%s: %s failed: %s.", device.name.c_str(),
                   device.hdmi ? "reading its displays" : "reading its jacks", error.what());
    device.shutdown();
  }
}
// Powers the analog codec down once nothing has played or recorded for kCodecIdleMicroseconds; the
// next stream powers it up.
base::Task sleepWhenIdle(BoundDevice &device) {
  try {
    while (!device.dead) {
      if (device.owner || device.capture.recording || !device.powered || device.suspended) {
        co_await device.idleChanged;
        continue;
      }
      auto idle = now() - device.idleSince;
      if (idle < kCodecIdleMicroseconds) {
        device.idleTimer.setAfter(std::chrono::microseconds(kCodecIdleMicroseconds - idle));
        auto status = co_await base::Awaitable(device.executor, device.idleTimer.handle());
        if (device.dead)
          co_return;
        require(status == SystemCallError::kSuccess, "HDA idle timer failed");
        continue;
      }
      auto held = co_await device.controls.lock();
      if (!device.dead && !device.owner && !device.capture.recording && device.powered &&
          !device.suspended && now() - device.idleSince >= kCodecIdleMicroseconds)
        co_await device.powerDown();
    }
  } catch (const std::exception &error) {
    base::logError("%s: powering the codec down failed: %s.", device.name.c_str(), error.what());
    device.shutdown();
  }
}
// Until the codec has been heard to send an unsolicited response, which only a display's change
// prompts, its pins are read every two seconds as well, so a codec that sends none still follows
// its displays. Linux's driver learns of changes from the GPU's driver instead. hdmipoll=0 on the
// boot line leaves it to unsolicited responses and the reads at discovery.
base::Task pollPins(BoundDevice &device) {
  try {
    while (!device.dead && !device.heard) {
      device.jackTimer.setAfter(std::chrono::seconds(2));
      auto status = co_await base::Awaitable(device.executor, device.jackTimer.handle());
      if (device.dead || device.heard)
        co_return;
      require(status == SystemCallError::kSuccess, "HDA pin timer failed");
      auto held = co_await device.controls.lock();
      if (!device.dead && !device.heard)
        co_await device.sensePorts("polling");
    }
  } catch (const std::exception &error) {
    base::logError("%s: reading its displays failed: %s.", device.name.c_str(), error.what());
    device.shutdown();
  }
}
constexpr const char *kInputClass = "audio-input";
} // namespace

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
      // An HDMI output names its pin.
      for (size_t index = 0; index < device_.ports.size(); ++index) {
        if (listed->identifier == device_.portIdentifier(device_.ports[index]))
          device_.port = index;
      }
      if (!device_.powered)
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
    // Once identified, submission consumes the lease even if validation or queuing fails. An
    // error never invites the producer to reuse a token that may have reached the device.
    slot.leased = false;
    slot.lease = 0;
    if (context.params().getFrames() != device_.periodBytes / 4) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    slot.done = slot.canceled = false;
    // The buffer is this submission's from here, including while it waits out a suspend: leased
    // again meanwhile, a second submission of it would take over the slot's one waiter.
    slot.busy = true;

    // Queued after waking, since a period queued now would be on a ring resume lays out afresh.
    while (device_.suspended && !device_.dead) {
      co_await device_.resumed;
    }

    // A stop that took the control lock on waking, ahead of this, canceled it and retired the
    // samples.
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
    device_.observedClock = device_.read<uint32_t>(kWallClock);
    device_.progressedAt = now();
    device_.running = true;
    device_.streamStarted.notify();
    device_.write<uint8_t>(device_.stream, 0x1c | kRun);
    if (co_await device_.wait<uint8_t>(device_.stream, kRun, kRun))
      context.reply();
    else {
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
      list[index].setKind(output.display ? ::AudioOutput::OutputKind::DISPLAY
                                         : ::AudioOutput::OutputKind::BUILT_IN);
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
  base::Async<SystemCallError> stopDevice() {
    try {
      co_return co_await device_.release();
    } catch (const std::exception &error) {
      base::logError("%s: audio stop failed: %s.", device_.name.c_str(), error.what());
      device_.shutdown();
      co_return SystemCallError::kCanceled;
    }
  }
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
    // Callers that have gone, with no call still being answered, and whose stop of the device has
    // run.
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
    if (!co_await device_.resume()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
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
class Hda : public rpc::DriverProvider::Service {
public:
  explicit Hda(base::Executor &executor) : executor_(executor) {}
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
    // Retain private memory even if initialization fails after enabling controller DMA.
    auto *bound = device.get();
    devices_.push_back(std::move(device));
    try {
      require(bound->registers.valid() && bound->dma.valid() &&
                  description.getDmaSize() >= kDmaSize,
              "HDA bind has no register or DMA allocation");
      auto rounded =
          (description.getRegisterOffset() + description.getRegisterSize() + kPageSize - 1) &
          ~(kPageSize - 1);
      bound->registerMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
      bound->configuration = reinterpret_cast<volatile uint8_t *>(bound->registerMapping.map(
                                 bound->registers, rounded, MemoryPermissions::kReadWrite,
                                 MemoryCache::kStrongUncacheable)) +
                             description.getRegisterOffset();
      bound->pci.probe(bound->configuration);
      bound->configureBus();
      base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
      rpc::DeviceManager::Client manager(transport);
      transport.start();
      auto needed = bound->pci.neededRegisters() | 1;
      for (unsigned bar = 0; bar < 6; ++bar) {
        if (!(needed & (1u << bar)))
          continue;
        auto request = manager.regionRequest();
        request.setIndex(1 + bar);
        auto response = co_await request.send();
        require(response.ok(), "HDA register BAR is absent");
        if (!bar)
          require(response.results().getSize() >= 0x400, "HDA register BAR is too small");
        auto offset = response.results().getOffset();
        auto length = (offset + response.results().getSize() + kPageSize - 1) & ~(kPageSize - 1);
        bound->regions.emplace_back(response.handles.pages.take());
        bound->regionMappings.push_back(base::Vmar::reserve(kCurrentAddressSpace, length));
        bound->bars[bar] = reinterpret_cast<volatile uint8_t *>(bound->regionMappings.back().map(
                               bound->regions.back(), length, MemoryPermissions::kReadWrite,
                               MemoryCache::kStrongUncacheable)) +
                           offset;
      }
      bound->mmio = bound->bars[0];
      bound->interrupt = base::InterruptRef::createMessage(bound->access, bound->messageAddress,
                                                           bound->messageData);
      const char *reason = nullptr;
      if (!bound->pci.programOneVector(bound->bars, bound->messageAddress, bound->messageData,
                                       reason))
        throw std::runtime_error(reason ? reason : "HDA MSI programming failed");
      transport.stop();
      bound->address = description.getDmaAddress();
      bound->dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, kDmaSize);
      bound->pool = reinterpret_cast<uint8_t *>(
          bound->dmaMapping.map(bound->dma, kDmaSize, MemoryPermissions::kReadWrite));
      bound->timer = base::Timer::create();
      bound->jackTimer = base::Timer::create();
      bound->idleTimer = base::Timer::create();
      co_await bound->initialize();
      bound->idleSince = now();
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
    if (bound->announces()) {
      executor_.spawn(watchPins(*bound));
    }
    if (bound->hdmi) {
      if (base::commandLineOption("hdmipoll") != "0") {
        executor_.spawn(pollPins(*bound));
      }
    } else {
      if (bound->jackPolled) {
        executor_.spawn(watchJack(*bound));
      }
      executor_.spawn(sleepWhenIdle(*bound));
    }
    base::logInfo("Took %s: HDA codec %#x, output stream %u, stereo S16 at 48000 Hz.",
                  bound->name.c_str(), bound->codecId, bound->streamIndex);
    context.handles.provider = std::move(pair.second);
    // initialize() put the controller through a reset before giving it anything.
    context.results().setReset(true);
    if (!bound->microphones.empty())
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
  ProviderImplementation(base::Executor &executor, Hda &driver)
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
  Hda &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::hda
int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid())
    return 1;
  desktop::hda::Hda driver(executor);
  desktop::hda::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
