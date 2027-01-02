/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's headphone jack
 *   Desktop Drivers
 **********************************************************/
#include "jack.h"

#include "../firmware/firmware.h"
#include "../firmware/pins.h"
#include "../gpio.h"

#include <array>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <utility>

namespace desktop::apple_sound {
namespace {
// How long the controller of the interrupt's pin may take to start, in microseconds.
constexpr uint64_t kPinPatience = 30'000'000;

// How long the codec is held in reset, in microseconds.
constexpr uint32_t kResetTime = 1000;
} // namespace

Jack::Jack(base::Executor &executor, std::string name, base::Channel transport)
    : executor_(executor), name_(std::move(name)),
      transport_(executor, std::move(transport), rpc::I2cDevice::kInterfaceId), device_(transport_),
      lock_(executor) {
  transport_.start();
}

base::Async<bool> Jack::pause(uint32_t microseconds) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(microseconds));
  co_return co_await base::Awaitable(executor_, timer.handle()) == SystemCallError::kSuccess;
}

base::Async<std::optional<uint8_t>> Jack::read(uint16_t address) {
  auto request = device_.transferRequest();
  std::array<uint8_t, 2> at{static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address)};
  request.setWrite(capnp::Data::Reader(at.data(), at.size()));
  request.setReadCount(1);
  auto answer = co_await request.send();
  if (!answer.ok() || (answer.results().getRead().size() != 1)) {
    base::logError("%s: register %04x could not be read: %ld.", name_.c_str(), address,
                   static_cast<long>(answer.status()));
    co_return std::nullopt;
  }
  co_return answer.results().getRead()[0];
}

base::Async<bool> Jack::write(uint16_t address, uint8_t value) {
  auto request = device_.transferRequest();
  std::array<uint8_t, 3> bytes{static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                               value};
  request.setWrite(capnp::Data::Reader(bytes.data(), bytes.size()));
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logError("%s: register %04x could not be written: %ld.", name_.c_str(), address,
                   static_cast<long>(answer.status()));
  }
  co_return answer.ok();
}

base::Async<bool> Jack::apply(std::span<const codec::Step> steps) {
  for (const auto &step : steps) {
    auto held = held_.find(step.address);
    if (held == held_.end()) {
      auto value = co_await read(step.address);
      if (!value) {
        co_return false;
      }
      held = held_.emplace(step.address, *value).first;
    }
    auto value = static_cast<uint8_t>((held->second & ~step.mask) | step.value);
    if (value != held->second) {
      if (!co_await write(step.address, value)) {
        held_.erase(step.address);
        co_return false;
      }
      held->second = value;
    }
    if (step.wait) {
      (void)co_await pause(step.wait);
    }
  }
  co_return true;
}

base::Async<bool> Jack::start(std::function<void()> changed) {
  changed_ = std::move(changed);
  auto ready = false;
  {
    auto lock = co_await lock_.lock();
    ready = co_await reset() && co_await apply(codec::kSetUp);
  }
  ready = ready && co_await listen();
  if (!ready) {
    base::logError("%s: the headphone jack cannot be used.", name_.c_str());
  }
  co_return ready;
}

base::Async<bool> Jack::reset() {
  auto opened = co_await device_.nodeRequest().send();
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.node.take(),
                              rpc::DevicetreeNode::kInterfaceId);
  rpc::DevicetreeNode::Client node(transport);
  transport.start();

  // The pin lets it run, whatever the property is called.
  auto status = co_await drivers::drivePin(executor_, name_, node, "reset-gpios", false);
  if (status == SystemCallError::kSuccess) {
    (void)co_await pause(kResetTime);
    status = co_await drivers::drivePin(executor_, name_, node, "reset-gpios", true);
    (void)co_await pause(codec::kStartTime);
  }
  transport.stop();
  if (status != SystemCallError::kSuccess) {
    co_return false;
  }

  uint32_t identity = 0;
  for (uint16_t i = 0; i < 3; ++i) {
    auto byte = co_await read(codec::kIdentity + i);
    if (!byte) {
      co_return false;
    }
    identity = (identity << 8) | *byte;
  }
  if ((identity >> codec::kIdentityShift) != codec::kExpected) {
    base::logError("%s is %06x, which is no codec this knows.", name_.c_str(), identity);
    co_return false;
  }
  auto revision = co_await read(codec::kRevision);
  base::logInfo("%s is a CS42L84, revision %02x.", name_.c_str(), revision.value_or(0));
  co_return true;
}

base::Async<bool> Jack::listen() {
  auto described = co_await device_.describeRequest().send();
  if (!described.ok() || !described.results().getInterrupt().getPresent()) {
    base::logError("%s has no interrupt.", name_.c_str());
    co_return false;
  }
  auto interrupt = described.results().getInterrupt();
  std::string controller = interrupt.getController().cStr();
  auto channel = co_await drivers::openByFirmwareName(executor_, "gpio", controller, kPinPatience);
  if (!channel.valid()) {
    base::logError("%s has no driver, and the headphone jack's interrupt is on it.",
                   controller.c_str());
    co_return false;
  }
  gpioTransport_ =
      std::make_unique<base::rpc::Client>(executor_, std::move(channel), rpc::Gpio::kInterfaceId);
  gpio_ = std::make_unique<rpc::Gpio::Client>(*gpioTransport_);
  gpioTransport_->start();

  pin_ = interrupt.getPin();
  auto request = gpio_->claimRequest();
  request.setPin(pin_);
  request.setLevel(interrupt.getLevel());
  request.setActiveLow(interrupt.getActiveLow());
  auto claimed = co_await request.send();
  if (!claimed.ok()) {
    base::logError("The headphone jack's interrupt, pin %u, could not be claimed: %ld.", pin_,
                   static_cast<long>(claimed.status()));
    co_return false;
  }
  event_ = claimed.handles.event.take();
  executor_.spawn(pump());

  // What was plugged in before raises no interrupt.
  co_return co_await look();
}

base::Task Jack::pump() {
  for (;;) {
    base::Awaitable fired(executor_, event_.handle(), drivers::kGpioFired | kSignalPeerClosed);
    if ((co_await fired != SystemCallError::kSuccess) || (fired.observed() & kSignalPeerClosed)) {
      base::logError("The controller of the headphone jack's interrupt has gone.");
      co_return;
    }
    event_.signal(drivers::kGpioFired, 0);
    (void)co_await look();

    auto request = gpio_->acknowledgeRequest();
    request.setPin(pin_);
    if (!(co_await request.send()).ok()) {
      base::logError("The headphone jack's interrupt could not be acknowledged.");
      co_return;
    }
  }
}

// The tip is the first to touch as a plug goes in, and passes the others on its way, so what it
// says counts once it has held for as long as the codec was told to wait. The ring only says that a
// plug moved after that, and what it is is looked for again.
base::Async<bool> Jack::look() {
  Plug was;
  {
    auto lock = co_await lock_.lock();
    was = plug_;
    (void)co_await read(codec::kPlugEvents);
    auto state = co_await read(codec::kPlugState);
    if (!state) {
      co_return false;
    }
    auto tip = codec::tipOf(*state);
    auto ring = codec::ringOf(*state);
    base::logDebug("%s: the jack is %02x.", name_.c_str(), *state);

    auto moved = (tip != tip_) || ((ring != ring_) && (ring == codec::Contact::kTouched));
    tip_ = tip;
    ring_ = ring;
    if ((tip == codec::Contact::kTouched) && moved) {
      if (!co_await sense()) {
        co_return false;
      }
    } else if (tip == codec::Contact::kOpen) {
      ring_ = codec::Contact::kOpen;
      plug_ = Plug::kNone;
      if (moved && !co_await apply(codec::kUnplugged)) {
        co_return false;
      }
    }
  }
  if (plug_ != was) {
    base::logInfo("%s: %s in the headphone jack.", name_.c_str(),
                  (plug_ == Plug::kNone)      ? "nothing"
                  : (plug_ == Plug::kHeadset) ? "a headset"
                                              : "headphones");
    changed_();
  }
  co_return true;
}

base::Async<bool> Jack::sense() {
  if (!co_await apply(codec::kSense)) {
    co_return false;
  }
  auto microphone = co_await read(codec::kMicrophone);
  auto state = co_await read(codec::kPlugState);
  if (!microphone || !state) {
    co_return false;
  }
  base::logDebug("%s: the plug is %02x and the jack %02x.", name_.c_str(), *microphone, *state);

  // One that moved meanwhile raises another interrupt once it holds.
  if (codec::tipOf(*state) != codec::Contact::kTouched) {
    tip_ = codec::Contact::kOpen;
    plug_ = Plug::kNone;
    co_return co_await apply(codec::kUnplugged);
  }
  if (codec::hasMicrophone(*microphone)) {
    plug_ = Plug::kHeadset;
    co_return co_await apply(codec::kSensedHeadset);
  }
  plug_ = Plug::kHeadphones;
  co_return co_await apply(codec::kSensedHeadphones);
}

base::Async<bool> Jack::use(bool &direction, bool on, std::span<const codec::Step> steps) {
  if (!on) {
    direction = false;
    auto last = !playing_ && !recording_;
    auto done = !last || co_await apply(codec::kClockOff);
    done = co_await apply(steps) && done;
    co_return (!last || co_await apply(codec::kPowerOff)) && done;
  }

  auto first = !playing_ && !recording_;
  direction = true;
  if (first && !co_await apply(codec::kPowerOn)) {
    co_return false;
  }
  if (!co_await apply(steps)) {
    co_return false;
  }
  if (!first) {
    co_return true;
  }
  if (!co_await apply(codec::kClockOn)) {
    co_return false;
  }
  for (unsigned looks = 0; looks < codec::kClockLooks; ++looks) {
    (void)co_await pause(codec::kClockLook);
    auto state = co_await read(codec::kClockState);
    if (!state) {
      co_return false;
    }
    if (*state & codec::kClockSettled) {
      co_return co_await apply(codec::kClockUse);
    }
  }
  base::logError("%s: its clock did not settle.", name_.c_str());
  co_return false;
}

base::Async<bool> Jack::play(bool on) {
  auto lock = co_await lock_.lock();
  if (on == playing_) {
    co_return true;
  }
  if (!on) {
    auto muted = co_await apply(codec::kMute);
    co_return co_await use(playing_, false, codec::kPlayOff) && muted;
  }
  co_return co_await use(playing_, true, codec::kPlayOn) && co_await apply(codec::kUnmute);
}

base::Async<bool> Jack::record(bool on) {
  auto lock = co_await lock_.lock();
  if (on == recording_) {
    co_return true;
  }
  co_return co_await use(recording_, on,
                         on ? std::span<const codec::Step>(codec::kRecordOn)
                            : std::span<const codec::Step>(codec::kRecordOff));
}
} // namespace desktop::apple_sound
