/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's headphone jack
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "codec.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <devicetree.rpc.h>
#include <functional>
#include <gpio.rpc.h>
#include <i2c.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace desktop::apple_sound {
// The codec a Mac's headphone jack is behind: what is plugged in, and its converters. It is made
// once and never destroyed, since what waits for its interrupt refers to it.
class Jack {
public:
  enum class Plug { kNone, kHeadphones, kHeadset };

  Jack(base::Executor &executor, std::string name, base::Channel transport);

  // Resets and sets up the codec, and calls `changed` then and each time what is plugged in
  // changes. False if it cannot be used.
  base::Async<bool> start(std::function<void()> changed);

  Plug plug() const { return plug_; }

  // Turns the headphones or the microphone on, and off. The port's clocks have to be on for all of
  // it.
  base::Async<bool> play(bool on);
  base::Async<bool> record(bool on);

private:
  base::Async<std::optional<uint8_t>> read(uint16_t address);
  base::Async<bool> write(uint16_t address, uint8_t value);
  base::Async<bool> apply(std::span<const codec::Step> steps);
  base::Async<bool> pause(uint32_t microseconds);

  base::Async<bool> reset();
  base::Async<bool> listen();
  base::Task pump();

  // Looks at what is plugged in now.
  base::Async<bool> look();
  base::Async<bool> sense();

  // Turns what both directions need on and off.
  base::Async<bool> use(bool &direction, bool on, std::span<const codec::Step> steps);

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::I2cDevice::Client device_;
  std::unique_ptr<base::rpc::Client> gpioTransport_;
  std::unique_ptr<rpc::Gpio::Client> gpio_;
  base::Event event_;
  uint16_t pin_ = 0;
  std::function<void()> changed_;

  // Held for a list of steps, and what the registers they change hold.
  base::AsyncMutex lock_;
  std::map<uint16_t, uint8_t> held_;

  Plug plug_ = Plug::kNone;
  codec::Contact tip_ = codec::Contact::kOpen;
  codec::Contact ring_ = codec::Contact::kOpen;
  bool playing_ = false;
  bool recording_ = false;
};
} // namespace desktop::apple_sound
