/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PS/2 controller driver
 *   Desktop Drivers
 **********************************************************/
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <ps2.capnp.h>
#include <ps2.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The 8042 keyboard controller, which on a PC is two serial ports behind two I/O registers. It is a
// bus rather than a keyboard driver, for the reason AHCI is a bus rather than a disk driver: what
// is on a port is decided by asking the device, and a keyboard and a pointer are different device
// classes. So this owns the registers, the two interrupt lines and the command sequencing, and
// publishes one child per working port for drivers/ps2kbd and drivers/ps2mouse to claim.
namespace desktop::i8042 {
namespace {

// The registers. Their numbers are architectural rather than assigned -- an 8042 is at 0x60 and
// 0x64 and nowhere else -- so what the firmware's I/O descriptors contribute is the permission to
// reach them rather than where they are. A machine whose description does not cover both is a
// machine this declines.
constexpr uint32_t kDataPort = 0x60;
constexpr uint32_t kCommandPort = 0x64;

// Status register, read from the command port.
constexpr uint8_t kStatusOutputFull = 1u << 0;
constexpr uint8_t kStatusInputFull = 1u << 1;

// Which port the byte in the output buffer came from. Reading it rather than trusting the interrupt
// number is what lets one drain serve both lines and lets a command tell its own answer from a
// report the other device sent meanwhile.
constexpr uint8_t kStatusAuxiliary = 1u << 5;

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

// Configuration byte. The two disable bits stop a port's clock, which is the same thing the enable
// and disable commands above do; both are written, because a controller that ignores one obeys the
// other.
constexpr uint8_t kConfigKeyboardInterrupt = 1u << 0;
constexpr uint8_t kConfigAuxiliaryInterrupt = 1u << 1;
constexpr uint8_t kConfigKeyboardDisabled = 1u << 4;
constexpr uint8_t kConfigAuxiliaryDisabled = 1u << 5;

// Turns the second scan code set the keyboard sends into the first, which is what ps2kbd decodes.
// Left on deliberately: it is what firmware leaves set, so it is the path a machine has already
// been through by the time this driver runs.
constexpr uint8_t kConfigTranslate = 1u << 6;

constexpr uint8_t kSelfTestPassed = 0x55;

// How long a register may stay busy before the controller is called dead. Reaching either of these
// means no 8042 answered, which is a machine to decline rather than one to wait on.
constexpr unsigned kBusyPolls = 100000;
constexpr unsigned kDrainLimit = 4096;

// What a command waits for its answer. Most replies arrive within a millisecond, but a reset runs
// the device's own self test first and a keyboard's takes most of half a second, so the whole wait
// is a second: a reply that has not arrived by then is a device that is not going to send one.
//
// Polled closely at first and then loosely, because the two cases want different things. A reply
// that is coming is wanted as soon as it lands, and a command asked for more bytes than it sends --
// which is how a driver tells whether the device on a port is the kind it drives -- waits the whole
// second out and should not spend a thousand round trips doing it.
constexpr uint64_t kPollInterval = 1000;
constexpr uint64_t kBriefWait = 20 * 1000;
constexpr uint64_t kSlowPollInterval = 20 * 1000;
constexpr uint64_t kResponseTimeout = 1000 * 1000;

// Reports held for a driver that is not reading. A keyboard sends three bytes for the longest key
// and a mouse four for a packet, so this is thousands of either.
constexpr size_t kStreamCapacity = 1024;
constexpr uint32_t kReadBatch = 64;
constexpr uint32_t kResponseLimit = 8;

constexpr unsigned kPortCount = 2;

uint8_t status() { return base::readPort8(kCommandPort); }

// Waits for the controller to take what was last written. Answers false for a controller that never
// empties its input buffer, which is one nothing further should be written to.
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

// One byte out of the output buffer, or false when there is none waiting. `auxiliary` says which
// port sent it.
bool readByte(uint8_t &byte, bool &auxiliary) {
  auto current = status();
  if (!(current & kStatusOutputFull)) {
    return false;
  }

  auxiliary = (current & kStatusAuxiliary) != 0;
  byte = base::readPort8(kDataPort);
  return true;
}

// One port's traffic: what it has sent that nobody has read, and the answer a command is collecting
// if one is outstanding.
struct Port {
  bool present = false;

  // Where a byte from this port goes. A command sets this, so that its own answer does not land in
  // the stream a class driver is reading and a report does not land in the answer.
  bool collecting = false;
  std::vector<uint8_t> response;

  std::deque<uint8_t> stream;

  // Signalled when the stream stops being empty, which is what a pending read waits on. A channel
  // rather than anything smaller because that is what the executor can wait for.
  base::Channel readyRead;
  base::Channel readyWrite;

  // The server on the far end of the channel this port was published with, which is what its class
  // driver speaks on. One per port and kept for the life of the driver.
  std::unique_ptr<rpc::Ps2Port::Server> server;
  uint64_t publication = 0;
};
} // namespace

// The controller itself: the registers, the routing and the command sequencing, shared by both
// ports and by both interrupt lines.
class Controller {
public:
  explicit Controller(base::Executor &executor) : executor_(executor), commandLock_(executor) {}

  base::Executor &executor() { return executor_; }
  Port &port(unsigned index) { return ports_[index]; }
  bool running() const { return running_; }

  // Whether a byte is sitting in the output buffer. What the pump asks after acknowledging a line.
  bool pending() const { return (status() & kStatusOutputFull) != 0; }

  // Brings the controller up: both ports quiet, the controller and each port tested, then whatever
  // passed enabled with its interrupt. False is a controller that did not answer, which is a device
  // to decline.
  bool start() {
    // Quiet first. Everything below reads answers off the data port, and a key pressed while it
    // runs would be read as one of them.
    if (!writeCommand(kDisableKeyboard) || !writeCommand(kDisableAuxiliary)) {
      return false;
    }

    flush();

    uint8_t configuration = 0;
    if (!readConfiguration(configuration)) {
      return false;
    }
    base::logDebug("PS/2 configuration is 0x%02x.", configuration);

    // Both ports stopped and neither raising a line, and every other bit left as the firmware set
    // it. Building the byte from scratch instead would clear bit two, which says the machine passed
    // its power-on test, and a controller told otherwise can decide to start over.
    auto quiet =
        static_cast<uint8_t>((configuration | kConfigKeyboardDisabled | kConfigAuxiliaryDisabled) &
                             ~(kConfigKeyboardInterrupt | kConfigAuxiliaryInterrupt));
    if (!writeConfiguration(quiet)) {
      return false;
    }

    // The controller's own test. It is allowed to reset everything it holds, so the configuration
    // goes back afterwards rather than being assumed to have survived.
    uint8_t result = 0;
    if (!commandResult(kSelfTest, result) || (result != kSelfTestPassed)) {
      base::logError("The PS/2 controller failed its self test with 0x%02x.", result);
      return false;
    }

    if (!writeConfiguration(quiet)) {
      return false;
    }

    // Whether there is a second port at all: enabling it clears the bit that stops its clock, and a
    // controller with only one port has no bit to clear.
    auto dual = false;
    if (writeCommand(kEnableAuxiliary)) {
      uint8_t probed = 0;
      dual = readConfiguration(probed) && !(probed & kConfigAuxiliaryDisabled);
      writeCommand(kDisableAuxiliary);
    }

    ports_[0].present = commandResult(kTestKeyboard, result) && !result;
    ports_[1].present = dual && commandResult(kTestAuxiliary, result) && !result;
    base::logDebug("PS/2 interface tests: first port %s, second port %s.",
                   ports_[0].present ? "present" : "absent",
                   ports_[1].present ? "present" : "absent");

    if (!ports_[0].present && !ports_[1].present) {
      base::logError("Neither PS/2 port passed its interface test.");
      return false;
    }

    auto running = static_cast<uint8_t>(quiet | kConfigTranslate);
    if (ports_[0].present) {
      running =
          static_cast<uint8_t>((running & ~kConfigKeyboardDisabled) | kConfigKeyboardInterrupt);
    }

    if (ports_[1].present) {
      running =
          static_cast<uint8_t>((running & ~kConfigAuxiliaryDisabled) | kConfigAuxiliaryInterrupt);
    }

    if (!writeConfiguration(running)) {
      return false;
    }

    if (ports_[0].present && !writeCommand(kEnableKeyboard)) {
      return false;
    }

    if (ports_[1].present && !writeCommand(kEnableAuxiliary)) {
      return false;
    }

    for (auto &port : ports_) {
      if (!port.present) {
        continue;
      }

      auto signal = base::Channel::create();
      port.readyRead = std::move(signal.first);
      port.readyWrite = std::move(signal.second);
    }

    running_ = true;
    return true;
  }

  // Everything waiting in the output buffer, routed to the port that sent it. Called from the
  // interrupt pump and from inside a command, which is why routing is by the status register rather
  // than by which line was raised: the answer a command is waiting for and a report from the other
  // device can be sitting in the same buffer.
  void drain() {
    uint8_t byte = 0;
    auto auxiliary = false;
    unsigned read = 0;
    for (; (read < kDrainLimit) && readByte(byte, auxiliary); ++read) {
      deliver(auxiliary ? 1u : 0u, byte);
    }
    if (read == kDrainLimit && !drainLimitReported_) {
      drainLimitReported_ = true;
      base::logWarning("PS/2 output drain reached its %u-byte limit.", kDrainLimit);
    }
  }

  base::Async<SystemCallError> command(unsigned index, uint8_t byte, uint32_t responses,
                                       std::vector<uint8_t> &answer) {
    auto held = co_await commandLock_.lock();
    if (!running_) {
      co_return SystemCallError::kCanceled;
    }

    auto &port = ports_[index];

    // Anything already waiting belongs to whatever came before this, so it is put away before the
    // command goes out rather than collected as the answer.
    drain();

    port.response.clear();
    port.collecting = true;

    auto addressed = (index == 0) || writeCommand(kWriteAuxiliary);
    if (!addressed || !writeData(byte)) {
      port.collecting = false;
      co_return SystemCallError::kTimedOut;
    }

    // Polled rather than left to the interrupt, because a port whose interrupt is off during
    // configuration still answers, and because the answer is wanted whether or not a line was
    // raised. The pump's own drain delivers into the same place if it gets there first.
    auto timer = base::Timer::create();
    uint64_t waited = 0;
    while (port.response.size() < responses) {
      drain();
      if ((port.response.size() >= responses) || (waited >= kResponseTimeout)) {
        break;
      }

      auto interval = (waited < kBriefWait) ? kPollInterval : kSlowPollInterval;
      timer.set(kSystemCallTimerRelative, interval);
      if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
        break;
      }

      waited += interval;
    }

    drain();
    port.collecting = false;
    answer = std::move(port.response);
    port.response.clear();

    co_return answer.empty() ? SystemCallError::kTimedOut : SystemCallError::kSuccess;
  }

  void stop() { running_ = false; }

private:
  void deliver(unsigned index, uint8_t byte) {
    if (index >= kPortCount) {
      return;
    }

    auto &port = ports_[index];
    if (port.collecting) {
      port.response.push_back(byte);
      return;
    }

    if (!port.readyWrite.valid()) {
      return;
    }

    auto wasEmpty = port.stream.empty();
    if (port.stream.size() == kStreamCapacity) {
      port.stream.pop_front();
    }

    port.stream.push_back(byte);

    // One signal per empty-to-occupied transition, which is what the reader consumes. A signal per
    // byte would leave a reader that took several at once with signals for bytes it already has.
    if (wasEmpty) {
      port.readyWrite.write(nullptr, 0, nullptr, 0);
    }
  }

  void flush() {
    uint8_t byte = 0;
    auto auxiliary = false;
    for (unsigned read = 0; (read < kDrainLimit) && readByte(byte, auxiliary); ++read) {
    }
  }

  bool commandResult(uint8_t command, uint8_t &result) {
    if (!writeCommand(command)) {
      return false;
    }

    for (unsigned poll = 0; poll < kBusyPolls; ++poll) {
      if (status() & kStatusOutputFull) {
        result = base::readPort8(kDataPort);
        return true;
      }
    }

    base::logError("PS/2 controller command 0x%02x did not answer after %u polls.", command,
                   kBusyPolls);
    return false;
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
  bool drainLimitReported_ = false;
};

namespace {
// One line, waited on for as long as the controller is up. Both lines run one of these and both do
// the same thing: everything in the output buffer is routed by the status register, so which line
// woke this up says only that there is something to read.
base::Task pump(Controller &controller, base::Interrupt &interrupt) {
  for (;;) {
    auto raised = co_await base::Awaitable(controller.executor(), interrupt.handle());
    if ((raised != SystemCallError::kSuccess) || !controller.running()) {
      co_return;
    }

    // Drained, acknowledged, and asked again. Both lines are edge triggered and masked from the
    // moment one arrives, so a byte the device put in the output buffer between the drain and the
    // acknowledgement raised an edge nothing was listening for -- unmasking does not raise it
    // again, and that byte would sit there until the next key was pressed. Looping while the
    // buffer still holds something is what stops one going missing. It ends: the buffer is one
    // byte deep and a drain empties it.
    do {
      controller.drain();
      interrupt.acknowledge();
    } while (controller.pending());
  }
}
} // namespace

// One published port, as a class driver talks to it. This is the far end of the transport channel
// the child was published with, so a class driver reaches it by being bound rather than by opening
// anything.
class PortService : public rpc::Ps2Port::Service {
public:
  PortService(Controller &controller, unsigned index) : controller_(controller), index_(index) {}

  base::rpc::Handled command(CommandContext context) override {
    auto responses = context.params().getResponses();
    if (responses > kResponseLimit) {
      responses = kResponseLimit;
    }

    std::vector<uint8_t> answer;
    auto status =
        co_await controller_.command(index_, context.params().getByte(), responses, answer);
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

      auto status = co_await base::Awaitable(controller_.executor(), port.readyRead.handle());
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }

      size_t bytes = 0;
      size_t handles = 0;
      status = base::channelRead(port.readyRead.handle(), nullptr, &bytes, nullptr, &handles);
      if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
        context.fail(status);
        co_return;
      }
    }

    // The signal for data that was already here when this call began, which would otherwise leave a
    // later read returning at once with nothing.
    size_t bytes = 0;
    size_t handles = 0;
    (void)base::channelRead(port.readyRead.handle(), nullptr, &bytes, nullptr, &handles);

    auto count = wanted < port.stream.size() ? wanted : port.stream.size();
    std::vector<uint8_t> taken;
    taken.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      taken.push_back(port.stream.front());
      port.stream.pop_front();
    }

    context.results().setBytes(capnp::Data::Reader(taken.data(), taken.size()));
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  unsigned index_;
};

// What somebody who opened the controller itself gets, which is nothing: a bus publishes its
// children and has no interface of its own. The same shape Xhci's has, for the same reason.
class BusCallers : public rpc::DeviceProvider::Service {
public:
  explicit BusCallers(Controller &controller) : controller_(controller) {}

  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    controller_.stop();
    held_.clear();
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  std::vector<base::Channel> held_;
};

// The driver as the Device Manager sees it.
//
// Two devices arrive here rather than one, because the firmware describes the controller and its
// second port separately: PNP0303 carries the registers and the first port's line, and PNP0F13
// carries only the second port's. Which of them is offered first is the device table's order and
// not this driver's to choose, so each bind keeps the line its device brought and the pumps are
// started once the device with the registers has been seen. A device offered again is a device
// already declined, so neither bind may decline for want of the other.
class I8042 : public rpc::DriverProvider::Service {
public:
  explicit I8042(base::Executor &executor)
      : executor_(executor), controller_(executor), callers_(controller_) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Interrupt line{base::InterruptRef(context.paramHandles.interrupt)};
    auto told = std::make_unique<base::Channel>(base::ChannelRef(context.paramHandles.manager));

    auto controller = false;
    for (auto identifier : description.getIdentifiers()) {
      if (std::string_view(identifier.cStr()) == "acpi:PNP0303") {
        controller = true;
      }
    }

    if (controller) {
      if (started_ || !grant(description)) {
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
        std::make_unique<rpc::DeviceProvider::Server>(executor_, pair.first.handle(), callers_);
    provider->start();
    providers_.push_back(std::move(provider));
    channels_.push_back(std::move(pair.first));

    base::logInfo("Took %s: the PS/2 %s, interrupt %u.", name.c_str(),
                  controller ? "controller" : "auxiliary port", description.getInterruptNumber());
    context.handles.provider = pair.second.release();
    context.reply();

    // After the reply, because the manager is inside this call and cannot take a publish until it
    // returns. Every bind of a bus driver owes the manager one `enumerated`, so the line that
    // brought no registers says so with nothing published.
    executor_.spawn(enumerate(std::move(told), controller));
    co_return;
  }

private:
  // The ports the firmware said this device decodes. Every range is taken, and the controller is
  // declined unless the two registers an 8042 has are among them: the numbers are architectural, so
  // a description that does not cover them is describing something else.
  bool grant(::Device::Reader description) {
    auto system = base::systemHandle();
    auto data = false;
    auto command = false;

    for (auto range : description.getPorts()) {
      auto first = range.getBase();
      auto count = range.getCount();

      base::logDebug("Requesting PS/2 I/O ports: base 0x%x, count %u.", first, count);
      try {
        base::grantIoPorts(system, first, count);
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
      base::logError("The firmware does not give the PS/2 controller 0x%x and 0x%x.", kDataPort,
                     kCommandPort);
      return false;
    }

    return true;
  }

  // A pump per line, once the controller is running. Counted rather than started at the bind that
  // brought the line, because a line taken before the controller was up has nothing to drain and
  // because the two binds and the two tasks they spawn can run in either order: what must not
  // happen is two pumps on one line, both acknowledging it.
  void startPumps() {
    if (!started_) {
      return;
    }

    while (pumped_ < lines_.size()) {
      executor_.spawn(pump(controller_, lines_[pumped_]));
      ++pumped_;
    }
  }

  // One child per working port, each carrying the channel its class driver will speak on, and then
  // the word that there will be no more. Both ports are published under the same identifier,
  // because which of them has a keyboard on it is not something this can know.
  base::Task enumerate(std::unique_ptr<base::Channel> told, bool controller) {
    base::rpc::Client transport(executor_, told->handle(), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    startPumps();

    if (controller) {
      for (unsigned index = 0; index < kPortCount; ++index) {
        auto &port = controller_.port(index);
        if (!port.present) {
          continue;
        }

        auto pair = base::Channel::create();
        services_[index] = std::make_unique<PortService>(controller_, index);
        port.server = std::make_unique<rpc::Ps2Port::Server>(executor_, pair.first.handle(),
                                                             *services_[index]);
        port.server->start();

        auto request = manager.publishRequest();
        request.setParent(node_);
        auto childName = std::string("i8042/port") + std::to_string(index + 1);
        request.setName(capnp::Text::Reader(childName.data(), childName.size()));

        auto specific = "ps2:port" + std::to_string(index + 1);
        auto names = request.initIdentifiers(2);
        names.set(0, capnp::Text::Reader(specific.data(), specific.size()));
        names.set(1, capnp::Text::Reader("ps2:port", 8));
        request.initRegisters(0);
        request.setInterruptNumber(0);
        request.setInterruptFlags(0);
        request.setMessageRequester(0xffffffffu);
        request.handles.transport = pair.second.release();

        auto response = co_await request.send();
        if (!response.ok()) {
          base::logError("Publishing %s failed with %ld.", childName.c_str(),
                         static_cast<long>(response.status()));
          continue;
        }

        port.publication = response.results().getDeviceId();
        channels_.push_back(std::move(pair.first));
      }
    }

    co_await manager.enumeratedRequest().send();
    transport.stop();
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
  std::vector<base::Channel> channels_;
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
        executor_, context.paramHandles.client, driver_);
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
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::i8042::I8042 driver(executor);
  desktop::i8042::ControllerProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run();
  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}
