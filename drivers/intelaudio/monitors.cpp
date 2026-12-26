/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monitors' sound over the display engine's codec
 *   Desktop Drivers
 **********************************************************/
#include "monitors.h"

#include <base/log.h>
#include <base/rpc/client.h>
#include <exception>
#include <utility>

#include "../firmware/firmware.h"

namespace desktop::intelaudio {
namespace {
constexpr const char *kDisplayClass = "display-audio";
// The codec's address on the link.
constexpr uint8_t kCodec = 2;
// STATESTS, where a codec that woke has its address's bit, and a link's block in the multi-link
// capability: its capabilities, its control with the power asked for and on, the streams it
// carries, and the codecs it has.
constexpr size_t kStateStatus = 0x0e;
constexpr size_t kLinkCap = 0x0, kLinkCtl = 0x4, kLinkStreams = 0x8, kLinkDevices = 0xc;
constexpr uint32_t kLinkAlternate = 1u << 28, kPowerOn = 1u << 16, kPowered = 1u << 23;
// How long the display's driver may still be waking with the machine, and how long a codec takes to
// ask for its address once its link has power: at least 521 us.
constexpr uint64_t kDisplayPatience = 2'000'000, kDisplayRetry = 50'000;
constexpr uint64_t kCodecPatience = 100'000;
constexpr uint64_t kReconnect = 1'000'000;
} // namespace

Monitors::Display::Display(base::Executor &executor, base::Channel channel)
    : transport(executor, std::move(channel), rpc::DisplayAudio::kInterfaceId), client(transport) {
  transport.start();
}

Monitors::Monitors(base::Executor &executor, std::string name, const Controller &controller,
                   std::function<void()> changed)
    : executor_(executor), name_(std::move(name)), controller_(controller),
      changed_(std::move(changed)),
      rings_(executor, name_, controller.registers, controller.pages, controller.address),
      codec_(*this) {}

bool Monitors::isLink(volatile uint8_t *block) {
  auto cap = *reinterpret_cast<volatile const uint32_t *>(block + kLinkCap);
  auto devices = *reinterpret_cast<volatile const uint16_t *>(block + kLinkDevices);
  return !(cap & kLinkAlternate) && (devices & (1u << kCodec));
}

base::Task Monitors::follow() {
  for (;;) {
    auto channel = co_await drivers::openByClass(executor_, kDisplayClass);
    if (!channel.valid())
      co_return;
    auto display = std::make_shared<Display>(executor_, std::move(channel));
    display_ = display;
    for (uint32_t generation = 0;;) {
      auto request = display->client.monitorsRequest();
      request.setSince(generation);
      auto answer = co_await request.send();
      if (!answer.ok())
        break;
      generation = answer.results().getGeneration();
      std::vector<Monitor> now;
      for (auto each : answer.results().getMonitors())
        now.push_back(
            {each.getPort(), each.getName().cStr(), each.getModel().cStr(), each.getLit()});
      lit_ = std::move(now);
      changed_();
    }
    display_.reset();
    display->transport.stop();
    lost_ = open_;
    lit_.clear();
    changed_();
    co_await sleep(executor_, kReconnect);
  }
}

base::Async<uint32_t> Monitors::send(uint8_t node, uint16_t verb, uint16_t payload) {
  co_return co_await rings_.send(kCodec, node, verb, payload);
}

base::Async<bool> Monitors::pause(uint64_t microseconds) {
  co_return co_await sleep(executor_, microseconds);
}

base::Async<bool> Monitors::power(bool on, bool wake) {
  auto display = display_;
  if (!display)
    co_return false;
  auto request = display->client.powerRequest();
  request.setOn(on);
  request.setWake(wake);
  auto answer = co_await request.send();
  co_return answer.ok();
}

void Monitors::powerLink(bool on) {
  auto control = read<uint32_t>(controller_.link, kLinkCtl);
  write<uint32_t>(controller_.link, kLinkCtl, on ? control | kPowerOn : control & ~kPowerOn);
}

template <typename Done> base::Async<bool> Monitors::waitFor(uint64_t microseconds, Done done) {
  auto deadline = now() + microseconds;
  while (!done()) {
    if (now() >= deadline)
      co_return false;
    co_await sleep(executor_, 100);
  }
  co_return true;
}

base::Async<bool> Monitors::open(uint8_t tag) {
  if (lost_)
    co_await close();
  if (open_)
    co_return true;
  auto patience = now() + kDisplayPatience;
  while (!co_await power(true, true)) {
    require(display_ != nullptr, "the display's driver is not there");
    require(now() < patience, "the display did not power the codec");
    co_await sleep(executor_, kDisplayRetry);
  }
  open_ = true;
  std::exception_ptr failure;
  try {
    co_await bringUp(tag);
  } catch (const std::exception &) {
    failure = std::current_exception();
  }
  if (failure) {
    co_await close();
    std::rethrow_exception(failure);
  }
  co_return true;
}

// As Linux's display_power and hda_codec_detect_mask have it: the codec has its wake signal, on its
// link it asks for its address, and then it takes commands.
base::Async<bool> Monitors::bringUp(uint8_t tag) {
  powerLink(true);
  bool powered = co_await waitFor(kCodecPatience, [this] {
    return (read<uint32_t>(controller_.link, kLinkCtl) & kPowered) != 0;
  });
  require(powered, "the display codec's link did not power up");
  write<uint16_t>(controller_.link, kLinkStreams, 0);
  co_await delay(executor_, 1000);
  bool woke = co_await waitFor(kCodecPatience, [this] {
    return (read<uint16_t>(controller_.registers, kStateStatus) & (1u << kCodec)) != 0;
  });
  if (!woke)
    base::logWarning("%s: the display codec did not say it woke (STATESTS %#x, link %#x).",
                     name_.c_str(), read<uint16_t>(controller_.registers, kStateStatus),
                     read<uint32_t>(controller_.link, kLinkCtl));
  write<uint16_t>(controller_.registers, kStateStatus, uint16_t{1} << kCodec);
  co_await power(true, false);
  co_await rings_.start();
  co_await codec_.start();
  write<uint16_t>(controller_.link, kLinkStreams, static_cast<uint16_t>(1u << tag));
  co_return true;
}

base::Async<bool> Monitors::play(uint8_t port, uint8_t tag) {
  require(codec_.has(port), "the display codec has no pin for the monitor's port");
  co_await codec_.play(port, tag);
  auto sense = co_await codec_.sense(port);
  base::logInfo("%s: playing to a monitor through pin %#x and converter %#x (sense %#x).",
                name_.c_str(), sense.pin, sense.converter, sense.sense);
  co_return true;
}

// A codec whose display sleeps with the machine is silent, and is not waited for.
base::Async<bool> Monitors::stop() {
  if (open_ && co_await power(true, false)) {
    try {
      co_await codec_.stop();
    } catch (const std::exception &error) {
      base::logWarning("%s: the display codec did not stop: %s.", name_.c_str(), error.what());
    }
  }
  co_return true;
}

base::Async<bool> Monitors::close() {
  lost_ = false;
  if (!std::exchange(open_, false))
    co_return true;
  if (co_await power(true, false)) {
    try {
      co_await codec_.sleep();
    } catch (const std::exception &error) {
      base::logWarning("%s: the display codec did not power down: %s.", name_.c_str(),
                       error.what());
    }
  }
  rings_.stop();
  if (!co_await waitFor(kCodecPatience, [this] { return rings_.stopped(); }))
    base::logWarning("%s: the display codec's command rings did not stop.", name_.c_str());
  write<uint16_t>(controller_.link, kLinkStreams, 0);
  powerLink(false);
  co_await power(false, false);
  co_return true;
}

void Monitors::reset() {
  open_ = lost_ = false;
  write<uint16_t>(controller_.link, kLinkStreams, 0);
  powerLink(false);
}

void Monitors::interrupt() {
  if (open_)
    rings_.interrupt();
}

void Monitors::abandon() {
  rings_.stop();
  rings_.abandon();
  if (open_)
    powerLink(false);
}
} // namespace desktop::intelaudio
