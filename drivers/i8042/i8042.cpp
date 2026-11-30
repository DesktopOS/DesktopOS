/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PS/2 controller driver
 *   Desktop Drivers
 **********************************************************/
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <optional>
#include <ps2.capnp.h>
#include <ps2.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The 8042 keyboard controller: on a PC, two serial ports behind two I/O registers. It is a bus
// rather than a keyboard driver, as AHCI is a bus rather than a disk driver: what is on each port
// is found by asking the device, and keyboards and pointers are different device classes. So this
// owns the registers, both interrupt lines and command sequencing, and publishes one child per
// working port for the drivers in drivers/ps2 to claim.
//
// A controller that offers active multiplexing has four auxiliary ports in place of one, and is put
// in that mode, as Linux puts it: a laptop's pointing stick and its touchpad's PS/2 side are then
// separate devices rather than merged by the controller, which answers some commands to the merged
// port late or not at all. See drivers/README.md#multiplexing.
namespace desktop::i8042 {
namespace {

// The registers. Their addresses are architectural (an 8042 is always at 0x60 and 0x64), so the
// firmware's I/O descriptors provide permission rather than location. A machine whose description
// does not cover both is declined.
constexpr uint32_t kDataPort = 0x60;
constexpr uint32_t kCommandPort = 0x64;

// Status register, read from the command port.
constexpr uint8_t kStatusOutputFull = 1u << 0;
constexpr uint8_t kStatusInputFull = 1u << 1;

// Which port the byte in the output buffer came from. Reading this rather than relying on the
// interrupt number lets one drain serve both lines and lets a command distinguish its reply from a
// report the other device sent meanwhile.
constexpr uint8_t kStatusAuxiliary = 1u << 5;

// While multiplexing, for a byte from an auxiliary port: which of the four sent it, in the two bits
// that otherwise report timeout and parity errors, and whether the byte reports an error instead of
// carrying data, in the bit that otherwise records the power-on test.
constexpr unsigned kStatusSourceShift = 6;
constexpr uint8_t kStatusMultiplexError = 1u << 2;

// Controller commands, written to the command port.
constexpr uint8_t kReadConfiguration = 0x20;
constexpr uint8_t kWriteConfiguration = 0x60;
constexpr uint8_t kDisableAuxiliary = 0xa7;
constexpr uint8_t kEnableAuxiliary = 0xa8;
constexpr uint8_t kTestAuxiliary = 0xa9;
constexpr uint8_t kSelfTest = 0xaa;
constexpr uint8_t kTestKeyboard = 0xab;
constexpr uint8_t kDisableKeyboard = 0xad;
constexpr uint8_t kEnableKeyboard = 0xae;

// Addresses the byte that follows to the second port instead of the first.
constexpr uint8_t kWriteAuxiliary = 0xd4;

// Puts the byte that follows in the output buffer as though the auxiliary port had sent it, which
// the multiplexing handshake uses.
constexpr uint8_t kLoopAuxiliary = 0xd3;

// While multiplexing: addresses what follows to auxiliary port 0 to 3, the byte written next to the
// data port or the controller command written next to the command port, such as kEnableAuxiliary.
constexpr uint8_t kMultiplexPrefix = 0x90;

// The handshake that turns multiplexing on, and the one that turns it off: three bytes looped
// through the auxiliary port, of which a multiplexing controller echoes the first two and answers
// the third with its version; turning it off, the third answer is not checked, as Linux does not
// check it. A version of 0xac is what USB legacy emulation answers, not a multiplexer's. From
// Linux's i8042_set_mux_mode, following the Active PS/2 Multiplexing specification.
constexpr uint8_t kMultiplexOn[] = {0xf0, 0x56, 0xa4};
constexpr uint8_t kMultiplexOff[] = {0xf0, 0xf6, 0xa5};
constexpr uint8_t kLegacyEmulationVersion = 0xac;
constexpr unsigned kMultiplexedPorts = 4;

// Configuration byte. The two disable bits stop a port's clock, as the enable and disable commands
// above do; both are written, since some controllers honor only one.
constexpr uint8_t kConfigKeyboardInterrupt = 1u << 0;
constexpr uint8_t kConfigAuxiliaryInterrupt = 1u << 1;
constexpr uint8_t kConfigKeyboardDisabled = 1u << 4;
constexpr uint8_t kConfigAuxiliaryDisabled = 1u << 5;

// Translates the keyboard's scan code set 2 into set 1, which ps2keyboard decodes. Left enabled
// deliberately: firmware leaves it set, so it is the configuration the machine has already
// exercised.
constexpr uint8_t kConfigTranslate = 1u << 6;

constexpr uint8_t kSelfTestPassed = 0x55;

// The lowest byte a device's reply to a command starts with: 0xfa acknowledges, 0xfc and 0xfd
// report a failure, 0xfe asks for the byte again, and 0xff reports an error.
constexpr uint8_t kFirstReply = 0xfa;

// How long a register may stay busy before the controller is considered dead. Reaching either means
// no 8042 responded, and the device is declined rather than waited on.
constexpr unsigned kBusyPolls = 100000;
constexpr unsigned kDrainLimit = 4096;

// How long a command waits for its reply, unless it asks for another wait, and the longest it may
// ask for. Most replies arrive within a millisecond; a reset runs the device's self test first, and
// asks for longer (see ps2.capnp).
//
// Polled frequently at first and then less often. A reply that is coming should be seen promptly,
// while a command asking for more bytes than the device sends (how a driver tests which kind of
// device is on a port) waits the full second and should not spend a thousand round trips doing so.
constexpr uint64_t kPollInterval = 1000;
constexpr uint64_t kBriefWait = 20 * 1000;
constexpr uint64_t kSlowPollInterval = 20 * 1000;
constexpr uint64_t kResponseTimeout = 1000 * 1000;
constexpr uint64_t kLongestResponseTimeout = 5000 * 1000;

// Reports buffered for a driver that is not reading. A keyboard sends at most three bytes per key
// and a mouse four per packet, so this holds thousands of either.
constexpr size_t kStreamCapacity = 1024;
constexpr uint32_t kReadBatch = 64;
constexpr uint32_t kResponseLimit = 8;

// The keyboard's port, then the auxiliary port, or the four auxiliary ports while multiplexing.
constexpr unsigned kPortCount = 1 + kMultiplexedPorts;

uint8_t status() { return base::readPort8(kCommandPort); }

// Waits for the controller to accept the last write. False if its input buffer never empties, in
// which case nothing more should be written.
bool settled() {
  for (unsigned poll = 0; poll < kBusyPolls; ++poll) {
    if (!(status() & kStatusInputFull)) {
      return true;
    }
  }

  return false;
}

bool writeCommand(uint8_t command) {
  if (!settled()) {
    return false;
  }

  base::writePort8(kCommandPort, command);
  return true;
}

bool writeData(uint8_t byte) {
  if (!settled()) {
    return false;
  }

  base::writePort8(kDataPort, byte);
  return true;
}

// One byte from the output buffer, or false if none is waiting. `from` is the status register as it
// was when the byte was read, which says which port sent it.
bool readByte(uint8_t &byte, uint8_t &from) {
  from = status();
  if (!(from & kStatusOutputFull)) {
    return false;
  }

  byte = base::readPort8(kDataPort);
  return true;
}

// One port's traffic: bytes it sent that nobody has read, and the reply a command is collecting, if
// any.
struct Port {
  bool present = false;

  // Where this port's bytes go. A command sets this, so its reply does not land in the stream a
  // class driver reads and reports do not land in the reply.
  bool collecting = false;
  std::vector<uint8_t> response;

  std::deque<uint8_t> stream;

  // When the interrupt that brought each byte of the stream arrived, and how many of the newest
  // have yet to be given it: bytes are drained before the line is acknowledged, which says when.
  std::deque<uint64_t> times;
  size_t unstamped = 0;

  // Reads waiting for the stream to fill, woken when a byte arrives and when the controller stops.
  // Made when the controller starts, for a present port; until then its bytes are dropped.
  std::unique_ptr<base::Waiters> ready;

  // The server on the channel this port was published with, which its class driver uses. One per
  // port, kept for the driver's lifetime.
  std::unique_ptr<rpc::Ps2Port::Server> server;
  uint64_t publication = 0;
};
} // namespace

// The controller: registers, routing and command sequencing, shared by both ports and interrupt
// lines.
class Controller {
public:
  explicit Controller(base::Executor &executor) : executor_(executor), commandLock_(executor) {}

  base::Executor &executor() { return executor_; }
  Port &port(unsigned index) { return ports_[index]; }
  bool running() const { return running_; }

  // Whether a byte is in the output buffer, which the pump checks after acknowledging a line.
  bool pending() const { return (status() & kStatusOutputFull) != 0; }

  // Gives the bytes drained since the last call the time an acknowledgement reported.
  void stamp(uint64_t arrived) {
    for (auto &port : ports_) {
      auto count = std::min(port.unstamped, port.times.size());
      for (auto at = port.times.size() - count; at < port.times.size(); ++at) {
        port.times[at] = arrived;
      }
      port.unstamped = 0;
    }
  }

  bool multiplexed() const { return multiplexed_; }

  // Initializes the controller and creates each present port's stream. False if the controller did
  // not respond, meaning the device should be declined.
  bool start() {
    if (!initialize()) {
      return false;
    }

    createStreams();
    running_ = true;
    return true;
  }

  // Firmware describes a device on the auxiliary port, so the port is used: tested and enabled by
  // the next initialization. Without one the port is left alone, as Linux leaves it when the
  // namespace has no pointer device (the Dell XPS 13 DX13260's PS2M reports itself absent).
  void describeAuxiliary() { auxiliaryDescribed_ = true; }

  // The auxiliary port's device arrived after the controller started without it: initializes the
  // controller again with the port, over the streams it already has, holding the command lock as a
  // command does. False if the controller did not start again.
  base::Async<bool> addAuxiliary() {
    auto held = co_await commandLock_.lock();
    if (!running_ || auxiliaryIncluded_) {
      co_return true;
    }

    auto started = initialize();
    createStreams();
    if (!started) {
      base::logError("The PS/2 controller did not start again with its auxiliary port.");
    }
    co_return started;
  }

  // Holds every port command until resume, which also waits out the one under way, and quiets the
  // controller: both ports stopped and their interrupts off. Firmware may reset it while the
  // machine sleeps. The controller and its auxiliary port are two devices, so this is asked twice,
  // and only the controller's call says whether its keyboard should wake the machine.
  //
  // A keyboard that should is then let run again, its port's clock and interrupt on, as Linux
  // leaves the controller for firmware (i8042_controller_reset restores the configuration firmware
  // had). A laptop's 8042 is usually its embedded controller, which may wake the machine for a key
  // the port would have reported, with nothing in the namespace to arm. The auxiliary port stays
  // stopped, since a pointer must not wake the machine. True if the keyboard was left running.
  base::Async<bool> suspend(bool keyboardWakes) {
    if (!suspendHeld_) {
      suspendHeld_.emplace(co_await commandLock_.lock());
      handBack();
    }

    if (keyboardWakes && ports_[0].present && !keyboardWakes_) {
      uint8_t configuration = 0;
      if (readConfiguration(configuration) &&
          writeConfiguration(static_cast<uint8_t>((configuration & ~kConfigKeyboardDisabled) |
                                                  kConfigKeyboardInterrupt))) {
        keyboardWakes_ = true;
      } else {
        base::logWarning("The PS/2 keyboard port could not be left running to wake the machine.");
      }
    }
    co_return keyboardWakes_;
  }

  // The machine is stopping: the controller goes back to the mode firmware expects, as Linux leaves
  // it, since a restart may not reset it. The stop can fail, so a later command brings it back.
  base::Async<bool> prepareToStop() {
    auto held = co_await commandLock_.lock();
    if (multiplexed_ && !handedBack_) {
      handBack();
      handedBack_ = true;
    }
    co_return true;
  }

  // Initializes the controller again as at bind, over the streams it already has; the keyboard and
  // pointer drivers then set their devices up again.
  base::Async<bool> resume() {
    if (!suspendHeld_) {
      co_return true;
    }

    auto started = restore();
    keyboardWakes_ = false;
    suspendHeld_.reset();
    co_return started;
  }

  // Initializes the controller again with the ports it was published with. False if it did not
  // start or no longer multiplexes as it did.
  bool restore() {
    auto was = multiplexed_;
    auto started = initialize();
    if (!started) {
      base::logError("The PS/2 controller did not start again.");
    } else if (multiplexed_ != was) {
      base::logError("The PS/2 controller %s multiplexing.",
                     was ? "no longer offers" : "now offers");
      started = false;
    }
    handedBack_ = false;
    return started;
  }

  // Initializes the controller: both ports quiet, the controller and each port tested, then each
  // passing port enabled with its interrupt. False if the controller did not respond.
  bool initialize() {
    // Quiet first, since everything below reads replies from the data port, and a key pressed
    // meanwhile would be read as one.
    if (!writeCommand(kDisableKeyboard) || !writeCommand(kDisableAuxiliary)) {
      return false;
    }

    flush();

    uint8_t configuration = 0;
    if (!readConfiguration(configuration)) {
      return false;
    }
    base::logDebug("PS/2 configuration is 0x%02x.", configuration);

    auto quiet = quieted(configuration);
    if (!writeConfiguration(quiet)) {
      return false;
    }

    // The controller's self test, which may reset its state, so the configuration is rewritten
    // afterward.
    uint8_t result = 0;
    if (!commandResult(kSelfTest, result) || (result != kSelfTestPassed)) {
      base::logError("The PS/2 controller failed its self test with 0x%02x.", result);
      return false;
    }

    if (!writeConfiguration(quiet)) {
      return false;
    }

    // Whether a second port exists: enabling it clears the bit that stops its clock, which a
    // single-port controller does not have. Asked only when firmware describes a device on it.
    auxiliaryIncluded_ = auxiliaryDescribed_;
    auto dual = false;
    if (auxiliaryDescribed_ && writeCommand(kEnableAuxiliary)) {
      uint8_t probed = 0;
      dual = readConfiguration(probed) && !(probed & kConfigAuxiliaryDisabled);
      writeCommand(kDisableAuxiliary);
    }

    ports_[0].present = commandResult(kTestKeyboard, result) && !result;
    auto auxiliary = dual && commandResult(kTestAuxiliary, result) && !result;
    base::logDebug("PS/2 interface tests: first port %s, second port %s.",
                   ports_[0].present ? "present" : "absent",
                   !auxiliaryDescribed_ ? "not described by firmware"
                   : auxiliary          ? "present"
                                        : "absent");

    if (!ports_[0].present && !auxiliary) {
      base::logError("Neither PS/2 port passed its interface test.");
      return false;
    }

    // Multiplexing, unless the boot command line says not to. The self test above ended any the
    // controller was in. Each multiplexed port is published whether or not a device is behind it,
    // as Linux registers each: a command to an empty one is answered with an error at once.
    multiplexed_ = false;
    uint8_t version = 0;
    if (auxiliary && (base::commandLineOption("i8042mux").value_or("") != "0") &&
        setMultiplexing(true, version)) {
      multiplexed_ = true;
      if (!versionReported_) {
        versionReported_ = true;
        base::logInfo("The PS/2 controller multiplexes four auxiliary ports, version %u.%u.",
                      version >> 4, version & 0xfu);
      }
    }

    for (unsigned index = 1; index < kPortCount; ++index) {
      ports_[index].present = multiplexed_ || ((index == 1) && auxiliary);
    }

    auto running = static_cast<uint8_t>(quiet | kConfigTranslate);
    if (ports_[0].present) {
      running =
          static_cast<uint8_t>((running & ~kConfigKeyboardDisabled) | kConfigKeyboardInterrupt);
    }

    if (auxiliary) {
      running =
          static_cast<uint8_t>((running & ~kConfigAuxiliaryDisabled) | kConfigAuxiliaryInterrupt);
    }

    // Each multiplexed port is enabled on its own before the auxiliary clock is let run, as Linux
    // orders it.
    if (multiplexed_) {
      for (unsigned index = 0; index < kMultiplexedPorts; ++index) {
        if (!writeCommand(static_cast<uint8_t>(kMultiplexPrefix + index)) ||
            !writeCommand(kEnableAuxiliary)) {
          return false;
        }
      }
    }

    if (!writeConfiguration(running)) {
      return false;
    }

    if (ports_[0].present && !writeCommand(kEnableKeyboard)) {
      return false;
    }

    if (auxiliary && !multiplexed_ && !writeCommand(kEnableAuxiliary)) {
      return false;
    }

    return true;
  }

  // Routes everything in the output buffer to the port that sent it. Called from the interrupt pump
  // and from within commands, so routing uses the status register rather than which line fired: a
  // command's reply and the other device's report can be in the same buffer.
  void drain() {
    uint8_t byte = 0;
    uint8_t from = 0;
    unsigned read = 0;
    for (; (read < kDrainLimit) && readByte(byte, from); ++read) {
      route(from, byte);
    }
    if (read == kDrainLimit && !drainLimitReported_) {
      drainLimitReported_ = true;
      base::logWarning("PS/2 output drain reached its %u-byte limit.", kDrainLimit);
    }
  }

  base::Async<SystemCallError> command(unsigned index, uint8_t byte, uint32_t responses,
                                       uint64_t timeout, std::vector<uint8_t> &answer) {
    auto held = co_await commandLock_.lock();
    if (!running_) {
      co_return SystemCallError::kCanceled;
    }

    auto &port = ports_[index];

    // Anything already waiting predates this command, so it is routed away before the command is
    // sent rather than taken as the reply.
    drain();

    // Multiplexing again after preparing for a stop that did not happen.
    if (handedBack_ && !restore()) {
      co_return SystemCallError::kUnexpected;
    }

    port.response.clear();
    port.collecting = true;
    commanding_ = index;

    auto addressed = (index == 0) ||
                     writeCommand(multiplexed_ ? static_cast<uint8_t>(kMultiplexPrefix + index - 1)
                                               : kWriteAuxiliary);
    if (!addressed || !writeData(byte)) {
      port.collecting = false;
      commanding_.reset();
      co_return SystemCallError::kTimedOut;
    }

    // Polled rather than interrupt-driven, since a port with its interrupt disabled during
    // configuration still replies, and the reply is needed regardless. If the pump's drain gets
    // there first it delivers to the same place.
    auto timer = base::Timer::create();
    uint64_t waited = 0;
    while (port.response.size() < responses) {
      drain();
      if ((port.response.size() >= responses) || (waited >= timeout)) {
        break;
      }

      auto interval = (waited < kBriefWait) ? kPollInterval : kSlowPollInterval;
      timer.setAfter(std::chrono::microseconds(interval));
      if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
        break;
      }

      waited += interval;
    }

    drain();
    port.collecting = false;
    commanding_.reset();
    answer = std::move(port.response);
    port.response.clear();

    co_return answer.empty() ? SystemCallError::kTimedOut : SystemCallError::kSuccess;
  }

  void stop() {
    running_ = false;
    for (auto &port : ports_) {
      if (port.ready) {
        port.ready->notify();
      }
    }
  }

private:
  // Delivers a byte read with status `from` to the port that sent it.
  //
  // While multiplexing, a byte reporting an error is a timeout or parity error when it is 0xfc to
  // 0xff, given to a command collecting from that port as 0xfe, a refusal, so the command fails at
  // once; one arriving otherwise has no one to tell and is dropped. Some controllers report an
  // error with data left intact and the port unclear, as Linux's i8042 notes, so another byte is
  // taken to be from the port a command is collecting from, if any.
  void route(uint8_t from, uint8_t byte) {
    if (!(from & kStatusAuxiliary)) {
      deliver(0, byte);
      return;
    }

    if (!multiplexed_) {
      deliver(1, byte);
      return;
    }

    unsigned index = 1 + ((from >> kStatusSourceShift) & 3u);
    if (from & kStatusMultiplexError) {
      if (byte >= 0xfc) {
        if (ports_[index].collecting) {
          deliver(index, 0xfe);
        }
        return;
      }

      if (commanding_) {
        index = *commanding_;
      }
    }

    deliver(index, byte);
  }

  void deliver(unsigned index, uint8_t byte) {
    if (index >= kPortCount) {
      return;
    }

    // A command's reply starts with its acknowledgement, a refusal or an error, all from 0xfa up. A
    // byte below that, arriving before any of them, was sent before the device read the command: a
    // key from a keyboard sent a command while it reports, as Set LEDs is. It goes to the stream,
    // as Linux's libps2 passes it on, rather than failing the command and losing the key.
    auto &port = ports_[index];
    if (port.collecting && (!port.response.empty() || (byte >= kFirstReply))) {
      port.response.push_back(byte);
      return;
    }

    if (!port.ready) {
      return;
    }

    if (port.stream.size() == kStreamCapacity) {
      port.stream.pop_front();
      port.times.pop_front();
    }

    port.stream.push_back(byte);
    port.times.push_back(0);
    ++port.unstamped;
    port.ready->notify();
  }

  void flush() {
    uint8_t byte = 0;
    uint8_t from = 0;
    for (unsigned read = 0; (read < kDrainLimit) && readByte(byte, from); ++read) {
    }
  }

  // Quiets the controller for firmware: both ports stopped with their interrupts off, then
  // multiplexing off, in Linux's order. With the command lock held.
  void handBack() {
    // A bare disable addresses no multiplexed port, so the configuration byte stops them.
    writeCommand(kDisableKeyboard);
    if (!multiplexed_) {
      writeCommand(kDisableAuxiliary);
    }
    flush();
    uint8_t configuration = 0;
    if (readConfiguration(configuration)) {
      writeConfiguration(quieted(configuration));
    }
    if (multiplexed_) {
      uint8_t version = 0;
      if (!setMultiplexing(false, version)) {
        base::logWarning("The PS/2 controller did not stop multiplexing.");
      }
      flush();
    }
  }

  // Runs the handshake that turns multiplexing on or off, and gives the version the controller
  // answers with. False if the controller does not multiplex. Run with the auxiliary port's
  // interrupt off, since the looped bytes arrive as though it had sent them.
  bool setMultiplexing(bool on, uint8_t &version) {
    flush();
    const auto &sequence = on ? kMultiplexOn : kMultiplexOff;
    uint8_t answer = 0;
    for (unsigned step = 0; step < 3; ++step) {
      if (!writeCommand(kLoopAuxiliary) || !writeData(sequence[step]) || !result(answer)) {
        return false;
      }

      auto echoed = answer == sequence[step];
      if ((step < 2) ? !echoed : (on && echoed)) {
        return false;
      }
    }

    if (on && (answer == kLegacyEmulationVersion)) {
      return false;
    }

    version = answer;
    return true;
  }

  bool commandResult(uint8_t command, uint8_t &value) {
    if (!writeCommand(command)) {
      return false;
    }

    if (!result(value)) {
      base::logError("PS/2 controller command 0x%02x got no reply after %u polls.", command,
                     kBusyPolls);
      return false;
    }
    return true;
  }

  // The byte the controller puts in its output buffer in answer to a command. False if none came.
  static bool result(uint8_t &value) {
    for (unsigned poll = 0; poll < kBusyPolls; ++poll) {
      if (status() & kStatusOutputFull) {
        value = base::readPort8(kDataPort);
        return true;
      }
    }

    return false;
  }

  // Both ports stopped with interrupts off, leaving every other bit as firmware set it. Building
  // the byte from scratch would clear bit 2, which records that the machine passed its power-on
  // test, and a controller told otherwise may reset itself.
  static uint8_t quieted(uint8_t configuration) {
    return static_cast<uint8_t>(
        (configuration | kConfigKeyboardDisabled | kConfigAuxiliaryDisabled) &
        ~(kConfigKeyboardInterrupt | kConfigAuxiliaryInterrupt));
  }

  // A stream for each present port that has none yet.
  void createStreams() {
    for (auto &port : ports_) {
      if (port.present && !port.ready) {
        port.ready = std::make_unique<base::Waiters>(executor_);
      }
    }
  }

  bool readConfiguration(uint8_t &configuration) {
    return commandResult(kReadConfiguration, configuration);
  }

  bool writeConfiguration(uint8_t configuration) {
    return writeCommand(kWriteConfiguration) && writeData(configuration);
  }

  base::Executor &executor_;
  base::AsyncMutex commandLock_;
  Port ports_[kPortCount];
  bool running_ = false;
  bool multiplexed_ = false;
  bool versionReported_ = false;

  // Whether firmware describes a device on the auxiliary port (its bind has arrived), and whether
  // the controller was last initialized with the port.
  bool auxiliaryDescribed_ = false;
  bool auxiliaryIncluded_ = false;

  // Multiplexing was turned off for a stop that has not happened yet.
  bool handedBack_ = false;

  // The port a command is collecting from.
  std::optional<unsigned> commanding_;

  // The command lock, held from suspend to resume.
  std::optional<base::AsyncMutex::Guard> suspendHeld_;

  // The keyboard port was left running through a suspend, to wake the machine.
  bool keyboardWakes_ = false;
  bool drainLimitReported_ = false;
};

namespace {
// Waits on one interrupt line while the controller is up. Both lines run one of these and behave
// identically: everything in the output buffer is routed by the status register, so the line only
// signals that something is readable.
base::Task pump(Controller &controller, base::Interrupt &interrupt) {
  for (;;) {
    auto raised = co_await base::Awaitable(controller.executor(), interrupt.handle());
    if ((raised != SystemCallError::kSuccess) || !controller.running()) {
      co_return;
    }

    // Drain, acknowledge, and check again. Both lines are edge-triggered and masked when they fire,
    // so a byte arriving between the drain and the acknowledgement raised an edge nobody saw;
    // unmasking does not replay it, and the byte would wait until the next keypress. Looping while
    // the buffer is non-empty prevents that. It terminates, since the buffer is one byte deep and a
    // drain empties it.
    do {
      controller.drain();
      controller.stamp(interrupt.acknowledge());
    } while (controller.pending());
  }
}
} // namespace

// One published port, as seen by its class driver. This is the far end of the transport channel the
// child was published with, so the class driver reaches it by being bound rather than by opening
// anything.
class PortService : public rpc::Ps2Port::Service {
public:
  PortService(Controller &controller, unsigned index) : controller_(controller), index_(index) {}

  base::rpc::Handled command(CommandContext context) override {
    auto responses = context.params().getResponses();
    if (responses > kResponseLimit) {
      responses = kResponseLimit;
    }

    uint64_t timeout = context.params().getWait() * uint64_t{1000};
    if (!timeout) {
      timeout = kResponseTimeout;
    }
    timeout = std::min(timeout, kLongestResponseTimeout);

    std::vector<uint8_t> answer;
    auto status = co_await controller_.command(index_, context.params().getByte(), responses,
                                               timeout, answer);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    context.results().setResponse(capnp::Data::Reader(answer.data(), answer.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = context.params().getCount();
    if (!wanted) {
      context.results().setBytes(capnp::Data::Reader(nullptr, 0));
      context.results().initTimes(0);
      context.reply();
      co_return;
    }

    if (wanted > kReadBatch) {
      wanted = kReadBatch;
    }

    auto &port = controller_.port(index_);
    while (port.stream.empty()) {
      if (!controller_.running()) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }

      co_await *port.ready;
    }

    auto count = wanted < port.stream.size() ? wanted : port.stream.size();
    std::vector<uint8_t> taken;
    taken.reserve(count);
    auto times = context.results().initTimes(static_cast<unsigned>(count));
    for (size_t i = 0; i < count; ++i) {
      taken.push_back(port.stream.front());
      times.set(static_cast<unsigned>(i), port.times.front());
      port.stream.pop_front();
      port.times.pop_front();
    }
    port.unstamped = std::min(port.unstamped, port.stream.size());

    context.results().setBytes(capnp::Data::Reader(taken.data(), taken.size()));
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  unsigned index_;
};

// Opening the controller itself provides nothing: a bus publishes its children and has no interface
// of its own. The same as Xhci's, for the same reason.
class BusCallers : public rpc::DeviceProvider::Service {
public:
  explicit BusCallers(Controller &controller) : controller_(controller) {}

  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    controller_.stop();
    held_.clear();
    context.reply();
    co_return;
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    auto keyboard = controller_.port(0).publication;
    auto wakers = context.params().getWakers();
    auto keyboardWakes =
        keyboard && std::find(wakers.begin(), wakers.end(), keyboard) != wakers.end();
    if (co_await controller_.suspend(keyboardWakes)) {
      context.results().setWake(::Wake::WAKE);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled prepareToStop(PrepareToStopContext context) override {
    (void)co_await controller_.prepareToStop();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (!co_await controller_.resume()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  std::vector<base::Channel> held_;
};

// The driver as the Device Manager sees it.
//
// Two devices arrive here, since firmware describes the controller and its second port separately:
// PNP0303 carries the registers and the first port's interrupt, and the pointer device (PNP0F13 or
// another of the identifiers Linux binds) only the second port's. The device table's order decides
// which arrives first, so each bind keeps its device's line, and the pumps start once the device
// with the registers has been seen. A declined device is not offered again, so neither bind may
// decline for lack of the other.
//
// The second port is used only once its device has arrived. Arriving first, it is part of the
// controller's start; arriving after, it has the controller initialized again with the port. Each
// port is published once, by whichever bind finds it present and unpublished.
class I8042 : public rpc::DriverProvider::Service {
public:
  explicit I8042(base::Executor &executor)
      : executor_(executor), controller_(executor), callers_(controller_) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Interrupt line = context.paramHandles.interrupt.take();
    auto told = std::make_unique<base::Channel>(context.paramHandles.manager.take());

    // Only for the ports: a grant lasts as long as the process, so the handle is not kept.
    base::Device access = context.paramHandles.access.take();

    auto controller = false;
    for (auto identifier : description.getIdentifiers()) {
      if (std::string_view(identifier.cStr()) == "acpi:PNP0303") {
        controller = true;
      }
    }

    if (!controller) {
      controller_.describeAuxiliary();
    }

    if (controller) {
      if (started_ || !grant(access, description)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      try {
        if (!controller_.start()) {
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
      } catch (const std::exception &thrown) {
        base::logError("Could not start the PS/2 controller: %s.", thrown.what());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      started_ = true;
      node_ = description.getNode();
    }

    if (line.valid()) {
      lines_.push_back(std::move(line));
    }

    auto pair = base::Channel::create();
    auto provider =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    provider->start();
    providers_.push_back(std::move(provider));

    base::logInfo("Took %s: the PS/2 %s, interrupt %u.", name.c_str(),
                  controller ? "controller" : "auxiliary port", description.getInterruptNumber());
    context.handles.provider = std::move(pair.second);
    context.reply();

    // After the reply, since the manager is inside this call and cannot accept a publish until it
    // returns. Every bus driver bind owes the manager one `enumerated`, so the bind without
    // registers reports it with nothing published.
    executor_.spawn(enumerate(std::move(told), controller));
    co_return;
  }

private:
  // The I/O ports the firmware says this device decodes, which are the only ones its device handle
  // opens. Every range is taken, and the controller is declined unless both 8042 registers are
  // included: their addresses are architectural, so a description without them describes something
  // else.
  bool grant(const base::Device &access, ::Device::Reader description) {
    auto data = false;
    auto command = false;

    for (auto range : description.getPorts()) {
      auto first = range.getBase();
      auto count = range.getCount();

      base::logDebug("Requesting PS/2 I/O ports: base 0x%x, count %u.", first, count);
      try {
        access.grantPorts(first, count);
      } catch (const std::exception &thrown) {
        base::logError("Could not take I/O ports 0x%x through 0x%x: %s.", first, first + count - 1,
                       thrown.what());
        return false;
      }
      base::logDebug("Granted PS/2 I/O ports: base 0x%x, count %u.", first, count);

      data = data || ((first <= kDataPort) && (kDataPort < first + count));
      command = command || ((first <= kCommandPort) && (kCommandPort < first + count));
    }

    if (!data || !command) {
      base::logError("The firmware description does not include PS/2 ports 0x%x and 0x%x.",
                     kDataPort, kCommandPort);
      return false;
    }

    return true;
  }

  // One pump per line, once the controller is running. Counted rather than started by the bind that
  // brought the line, since a line taken before the controller is up has nothing to drain, and the
  // two binds and their tasks can run in either order: two pumps must never acknowledge one line.
  void startPumps() {
    if (!started_) {
      return;
    }

    while (pumped_ < lines_.size()) {
      executor_.spawn(pump(controller_, lines_[pumped_]));
      ++pumped_;
    }
  }

  // One child per working port, each with the channel its class driver will use, followed by the
  // enumeration-complete report. Both ports are published under the same identifier, since this
  // cannot know which one has the keyboard.
  base::Task enumerate(std::unique_ptr<base::Channel> told, bool controller) {
    base::rpc::Client transport(executor_, std::move(*told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    startPumps();

    if (!controller && started_) {
      co_await controller_.addAuxiliary();
    }

    if (started_) {
      for (unsigned index = 0; index < kPortCount; ++index) {
        auto &port = controller_.port(index);
        if (!port.present || port.server) {
          continue;
        }

        auto pair = base::Channel::create();
        services_[index] = std::make_unique<PortService>(controller_, index);
        port.server = std::make_unique<rpc::Ps2Port::Server>(executor_, std::move(pair.first),
                                                             *services_[index]);
        port.server->start();

        // The keyboard's port and the auxiliary port are port1 and port2, as firmware numbers
        // them; multiplexed auxiliary ports are aux0 to aux3, as the specification numbers them.
        auto suffix = (index && controller_.multiplexed()) ? "aux" + std::to_string(index - 1)
                                                           : "port" + std::to_string(index + 1);
        auto request = manager.publishRequest();
        request.setParent(node_);
        auto childName = "i8042/" + suffix;
        request.setName(capnp::Text::Reader(childName.data(), childName.size()));

        auto specific = "ps2:" + suffix;
        auto names = request.initIdentifiers(2);
        names.set(0, capnp::Text::Reader(specific.data(), specific.size()));
        names.set(1, capnp::Text::Reader("ps2:port", 8));
        request.initRegisters(0);
        request.setInterruptNumber(0);
        request.setInterruptFlags(0);
        request.setMessageRequester(0xffffffffu);
        request.handles.transport = std::move(pair.second);

        auto response = co_await request.send();
        if (!response.ok()) {
          base::logError("Publishing %s failed with %ld.", childName.c_str(),
                         static_cast<long>(response.status()));
          continue;
        }

        port.publication = response.results().getDeviceId();
      }
    }

    co_await manager.enumeratedRequest().send();
    *told = transport.take();
    managerChannels_.push_back(std::move(told));
    co_return;
  }

  base::Executor &executor_;
  Controller controller_;
  BusCallers callers_;
  bool started_ = false;
  uint32_t node_ = 0;
  std::deque<base::Interrupt> lines_;
  size_t pumped_ = 0;
  std::vector<std::unique_ptr<base::Channel>> managerChannels_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;
  std::unique_ptr<PortService> services_[kPortCount];
};

class ControllerProvider : public rpc::Provider::Service {
public:
  ControllerProvider(base::Executor &executor, I8042 &driver)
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
  I8042 &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::i8042

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::i8042::I8042 driver(executor);
  desktop::i8042::ControllerProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
