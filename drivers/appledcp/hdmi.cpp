/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's HDMI port
 *   Desktop Drivers
 **********************************************************/
#include "hdmi.h"

#include "../firmware/firmware.h"
#include "../firmware/pins.h"
#include "../gpio.h"
#include "../rtkit/coprocessor.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::apple_dcp {
namespace {
// Its endpoints, in the order they are started, and the services that are used. The port is the
// first of two.
constexpr uint32_t kSystemEndpoint = 0x20;
constexpr uint32_t kDisplayEndpoint = 0x28;
constexpr uint32_t kStartingEndpoint = 0x23;
constexpr uint32_t kPortEndpoint = 0x2a;
constexpr const char *kPortService = "dcpdptx-port-epic";
constexpr const char *kDisplayService = "dcpav-service-epic";

// How long each thing may take, in microseconds.
constexpr uint64_t kPatience = 1000 * 1000;
constexpr uint64_t kLinkPatience = 2 * 1000 * 1000;
constexpr uint64_t kPinPatience = 30 * 1000 * 1000;

// How long a plug is given to settle, and how often what is there is asked after while it shows
// nothing.
constexpr uint64_t kSettling = 500 * 1000;
constexpr uint64_t kLook = 1000 * 1000;

// Larger than what HDMI 2.0 carries, which is what the port has. The frame has memory only for what
// of it is drawn in.
constexpr uint32_t kLargestWidth = 5120;
constexpr uint32_t kLargestHeight = 2160;
constexpr uint32_t kIdentifier = 1;
} // namespace

HdmiPort::HdmiPort(base::Executor &executor, std::string name, rpc::DevicetreeNode::Client &node,
                   rpc::DeviceManager::Client &manager, base::Device device,
                   std::unique_ptr<Engine> engine, Displays &displays)
    : executor_(executor), name_(std::move(name)), node_(node), manager_(manager),
      device_(std::move(device)), engine_(std::move(engine)), displays_(displays),
      screen_(executor, *engine_, device_.duplicate(),
              {.identifier = kIdentifier,
               .name = "HDMI-A-1",
               .builtIn = false,
               .camera = {},
               .width = kLargestWidth,
               .height = kLargestHeight}) {}

base::Task HdmiPort::run() {
  auto started = false;
  try {
    started = co_await start();
  } catch (const std::exception &thrown) {
    base::logError("%s: %s.", name_.c_str(), thrown.what());
  }
  if (!started) {
    base::logError("The HDMI port cannot be used.");
    co_return;
  }
  base::logInfo("%s runs the HDMI port.", name_.c_str());
  displays_.add(screen_);
  while (co_await follow()) {
  }

  base::logError("The HDMI port can no longer be used.");
  screen_.disconnect();
  (void)co_await screen_.putOut();
  displays_.changed();
}

base::Async<bool> HdmiPort::start() {
  // The chip that makes HDMI of what the PHY sends also says whether anything is plugged in.
  for (auto pin : {"hdmi-pwren-gpios", "dp2hdmi-pwren-gpios"}) {
    if (co_await drivers::drivePin(executor_, name_, node_, pin, true) !=
        SystemCallError::kSuccess) {
      co_return false;
    }
  }
  if (!co_await startPhy() || !co_await openPin() || !co_await engine_->wake() ||
      !co_await open(kSystemEndpoint, system_) || !co_await open(kDisplayEndpoint, display_) ||
      !co_await open(kStartingEndpoint, starting_) || !co_await open(kPortEndpoint, port_)) {
    co_return false;
  }
  if (!co_await engine_->within([this] { return find(port_, kPortService) != nullptr; },
                                kPatience)) {
    base::logError("%s has no port.", name_.c_str());
    co_return false;
  }
  if (!co_await engine_->start()) {
    co_return false;
  }

  // The boot loader leaves it on.
  co_return co_await plugged() || co_await engine_->turnOff();
}

base::Async<bool> HdmiPort::startPhy() {
  auto calibration = co_await phyRegisters_.describe(executor_, node_, manager_, name_.c_str());
  auto crossbar = co_await rtkit::companion(node_, manager_, "mux-controls");
  auto request = node_.propertyRequest();
  request.setName("apple,dptx-phy");
  auto number = co_await request.send();
  if (!calibration || !crossbar || (crossbar->registers.size() < kCrossbarSize) || !number.ok() ||
      (number.results().getValue().size() != sizeof(phyNumber_))) {
    base::logError("%s does not have what its port needs.", name_.c_str());
    co_return false;
  }
  std::memcpy(&phyNumber_, number.results().getValue().begin(), sizeof(phyNumber_));
  phyNumber_ = __builtin_bswap32(phyNumber_);

  crossbar_.registers = std::move(crossbar->registers);
  connectCrossbar(crossbar_);
  lanes_.phy = std::make_unique<apple_phy::Phy>(phyRegisters_, std::move(*calibration));
  lanes_.phy->rest();
  if (!lanes_.phy->start(apple_phy::Lanes::kDisplay, false)) {
    base::logError("The PHY of %s did not turn on.", name_.c_str());
    co_return false;
  }
  co_return true;
}

bool HdmiPort::PhyLanes::setRate(uint32_t rate) {
  constexpr struct {
    uint32_t rate;
    apple_phy::DisplayRate name;
  } kRates[] = {
      {0x06, apple_phy::DisplayRate::kRbr},
      {0x0a, apple_phy::DisplayRate::kHbr},
      {0x14, apple_phy::DisplayRate::kHbr2},
      {0x1e, apple_phy::DisplayRate::kHbr3},
  };
  for (const auto &each : kRates) {
    if (each.rate == rate) {
      auto done = phy->setRate(each.name);
      if (!done) {
        base::logWarning("The PHY of the HDMI port did not take the rate %u.", rate);
      }
      return done;
    }
  }
  return false;
}

// Claimed for when it rises. That what was plugged in is gone is the coprocessor's to say.
base::Async<bool> HdmiPort::openPin() {
  auto request = node_.pinRequest();
  request.setProperty("hdmi-hpd-gpios");
  auto found = co_await request.send();
  if (!found.ok()) {
    co_return false;
  }
  auto pin = found.results().getPin();
  auto channel = co_await drivers::openByFirmwareName(executor_, "gpio", pin.getController().cStr(),
                                                      kPinPatience);
  if (!channel.valid()) {
    base::logError("%s is wired to %s, which has no driver.", name_.c_str(),
                   pin.getController().cStr());
    co_return false;
  }
  pin_.transport =
      std::make_unique<base::rpc::Client>(executor_, std::move(channel), rpc::Gpio::kInterfaceId);
  pin_.gpio = std::make_unique<rpc::Gpio::Client>(*pin_.transport);
  pin_.transport->start();
  pin_.number = pin.getPin();
  pin_.activeLow = pin.getActiveLow();

  auto claim = pin_.gpio->claimRequest();
  claim.setPin(pin_.number);
  claim.setLevel(false);
  claim.setActiveLow(pin_.activeLow);
  auto claimed = co_await claim.send();
  if (!claimed.ok()) {
    base::logError("%s could not claim pin %u: %ld.", name_.c_str(), pin_.number,
                   static_cast<long>(claimed.status()));
    co_return false;
  }
  pin_.event = claimed.handles.event.take();
  co_return true;
}

base::Async<bool> HdmiPort::open(uint32_t number, Endpoint &endpoint) {
  Services::Host host;
  host.allocate = [this](size_t size) -> std::optional<Services::Shared> {
    try {
      memory_.push_back(allocate(device_, size));
    } catch (const std::exception &) {
      return std::nullopt;
    }
    std::memset(memory_.back().bytes, 0, memory_.back().size);
    return Services::Shared{memory_.back().bytes, memory_.back().address};
  };
  host.send = [this, number](uint64_t message) { engine_->send(number, message); };
  host.fence = [] { base::deviceFence(); };
  host.announced = [this, &endpoint](const Services::Service &service) {
    base::logDebug("%s has %s (%s) %lld.", name_.c_str(), service.name.c_str(),
                   service.provider.c_str(), static_cast<long long>(service.unit));
    endpoint.announced.push_back(service);
    engine_->notify();
  };
  host.withdrawn = [&endpoint](uint32_t channel) {
    std::erase_if(endpoint.announced, [channel](const Services::Service &service) {
      return service.channel == channel;
    });
  };
  host.asked = [this, &endpoint](uint32_t, uint32_t function, std::span<const uint8_t> input,
                                 std::span<uint8_t> output) {
    auto wait = (&endpoint == &port_) ? link_.answer(function, input, output) : 0;
    engine_->notify();
    return wait;
  };
  host.later = [this](uint32_t milliseconds, std::function<void()> then) {
    executor_.spawn(after(milliseconds, std::move(then)));
  };
  endpoint.services = std::make_unique<Services>(std::move(host));

  auto opened = engine_->open(number, [this, number, &endpoint](uint64_t message) {
    if (!endpoint.services->take(message)) {
      base::logWarning("%s sent %s on endpoint %#x.", name_.c_str(),
                       endpoint.services->failure().c_str(), number);
    }
    engine_->notify();
  });
  if (opened) {
    endpoint.services->start();
    opened =
        co_await engine_->within([&endpoint] { return endpoint.services->ready(); }, kPatience);
  }
  if (!opened) {
    base::logError("%s did not start endpoint %#x.", name_.c_str(), number);
  }
  co_return opened;
}

const Services::Service *HdmiPort::find(const Endpoint &endpoint, const char *name) const {
  auto found = std::find_if(
      endpoint.announced.begin(), endpoint.announced.end(),
      [&](const Services::Service &service) { return (service.name == name) && !service.unit; });
  return (found != endpoint.announced.end()) ? &*found : nullptr;
}

base::Async<std::optional<std::vector<uint8_t>>> HdmiPort::use(Endpoint &endpoint, const char *name,
                                                               Request request) {
  struct Outcome {
    bool finished = false;
    bool returned = false;
    std::vector<uint8_t> output;
  };
  auto outcome = std::make_shared<Outcome>();
  auto service = find(endpoint, name);
  auto called =
      service && endpoint.services->call(
                     service->channel, request.group, request.command, request.input, request.size,
                     [this, outcome](bool returned, std::span<const uint8_t> output) {
                       outcome->finished = true;
                       outcome->returned = returned;
                       outcome->output.assign(output.begin(), output.end());
                       engine_->notify();
                     });
  if (!called || !co_await engine_->within([outcome] { return outcome->finished; }, kPatience) ||
      !outcome->returned) {
    base::logWarning("%s did not do %u of %s.", name_.c_str(), request.command, name);
    co_return std::nullopt;
  }
  co_return std::move(outcome->output);
}

base::Task HdmiPort::after(uint32_t milliseconds, std::function<void()> then) {
  (void)co_await sleep(uint64_t{milliseconds} * 1000);
  then();
}

base::Async<bool> HdmiPort::sleep(uint64_t microseconds) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(microseconds));
  co_return (co_await base::Awaitable(executor_, timer.handle())) == SystemCallError::kSuccess;
}

// Whether something is plugged in.
base::Async<bool> HdmiPort::plugged() {
  auto request = pin_.gpio->readRequest();
  request.setPin(pin_.number);
  auto read = co_await request.send();
  co_return read.ok() && (read.results().getLevel() != pin_.activeLow);
}

// Waits for something to be plugged in. False if that can no longer be told.
base::Async<bool> HdmiPort::plug() {
  while (!co_await plugged()) {
    base::Awaitable fired(executor_, pin_.event.handle(), drivers::kGpioFired | kSignalPeerClosed);
    if (((co_await fired) != SystemCallError::kSuccess) || (fired.observed() & kSignalPeerClosed)) {
      base::logError("The pin of the HDMI port has gone.");
      co_return false;
    }
    pin_.event.signal(drivers::kGpioFired, 0);
    auto acknowledge = pin_.gpio->acknowledgeRequest();
    acknowledge.setPin(pin_.number);
    (void)co_await acknowledge.send();
    (void)co_await sleep(kSettling);
  }
  co_return engine_->failure().empty();
}

// Waits for what is plugged in to be a display that says what it can show. False if it is gone
// before.
base::Async<bool> HdmiPort::display() {
  auto there = [this] { return engine_->connected() && !engine_->modes().empty(); };
  while (!co_await engine_->within(there, kLook)) {
    if (!engine_->failure().empty() || !co_await plugged()) {
      co_return false;
    }
  }
  co_return true;
}

// Has the display be the output's until it is gone.
base::Async<bool> HdmiPort::show() {
  std::vector<uint8_t> edid;
  (void)co_await engine_->within([this] { return find(display_, kDisplayService) != nullptr; },
                                 kPatience);
  if (auto read = co_await use(display_, kDisplayService, readEdid())) {
    edid = edidIn(*read);
  }
  if (edid.empty()) {
    base::logWarning("The display in the HDMI port has no EDID.");
  }
  if (engine_->gone() || engine_->modes().empty()) {
    co_return engine_->failure().empty();
  }
  screen_.connect(engine_->modes(), std::move(edid));
  const auto &modes = screen_.modes();
  if (modes.empty()) {
    base::logWarning("The display in the HDMI port has no mode this can show.");
  } else {
    base::logInfo("There is a display in the HDMI port: %ux%u at %u mHz and %zu other modes, over "
                  "%u lanes at %u Mbit/s.",
                  modes.front().width, modes.front().height, modes.front().refreshMillihertz,
                  modes.size() - 1, link_.count(), link_.rate() * 270);
  }
  displays_.changed();

  auto running = co_await engine_->become([this] { return engine_->gone(); });
  base::logInfo("The display in the HDMI port is gone.");
  screen_.disconnect();
  (void)co_await screen_.putOut();
  displays_.changed();
  co_return running;
}

// Waits for something to be plugged in, and has it shown on for as long as it is. False once
// nothing more can be.
base::Async<bool> HdmiPort::follow() {
  if (!co_await plug()) {
    co_return false;
  }
  link_.forget();
  auto connected = co_await use(port_, kPortService, connectTo(phyNumber_));
  if (connected && !connectedTo(phyNumber_, *connected)) {
    base::logWarning("%s did not connect to its PHY.", name_.c_str());
  }
  (void)co_await use(port_, kPortService, requestDisplay());
  if (!co_await engine_->within([this] { return link_.up(); }, kLinkPatience)) {
    base::logWarning("The link of the HDMI port is not up.");
  }
  while (co_await display()) {
    if (!co_await show()) {
      co_return false;
    }
  }
  (void)co_await use(port_, kPortService, releaseDisplay());
  co_return engine_->failure().empty();
}
} // namespace desktop::apple_dcp
