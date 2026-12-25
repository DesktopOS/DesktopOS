/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Voice over USB
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "reassembler.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

namespace desktop::bluetooth {
// The voice packets of a controller reached over USB, which cross the interface after its HCI one
// on an isochronous endpoint each way (Core 5.3, Vol 4, Part B, 2.1.1). The interface's alternate
// settings differ in how much their endpoints carry each millisecond, and one is selected for as
// long as there is voice, since the bus keeps what it carries from other devices.
class UsbVoice {
public:
  // `deliver` takes each whole packet that arrives.
  using Deliver = std::function<void(const uint8_t *, size_t)>;

  UsbVoice(base::Executor &executor, std::string name, Deliver deliver);
  ~UsbVoice();

  // Reads what the interface numbered `number` offers, of the device `usb` reaches, which has to
  // outlive this.
  base::Async<bool> find(rpc::UsbDevice::Client &usb, uint8_t number);

  // Whether the controller carries voice.
  bool available() const { return !settings_.empty(); }

  // What a link needs: the bytes it carries in a millisecond, header included, the length of a
  // packet it is best carried in whole, or none, and its handle.
  struct Wanted {
    uint16_t bytes = 0, whole = 0, handle = 0;
  };

  // Begins to carry a link's voice, or with nothing wanted ends, and has `done` told whether it
  // does. Overtaken by another call, it is not told.
  void set(std::optional<Wanted> wanted, std::function<void(bool)> done);

  // Sends a packet, or drops it when nothing is carried or too many wait.
  void send(std::span<const uint8_t> packet);

private:
  // An alternate setting, and the least of what its endpoints take in a millisecond.
  struct Setting {
    uint8_t number = 0;
    uint16_t bytes = 0;
  };
  struct Link;

  base::Task settle();
  base::Async<bool> begin(Wanted wanted);
  base::Async<bool> end();
  base::Task read(std::shared_ptr<Link> link);
  static base::Task sendBlock(std::shared_ptr<Link> link, uint32_t block,
                              std::vector<uint16_t> lengths);

  base::Executor &executor_;
  std::string name_;
  Deliver deliver_;
  rpc::UsbDevice::Client *usb_ = nullptr;
  uint8_t number_ = 0;
  std::vector<Setting> settings_;

  // What was asked for last, how many times something was, and how many of those were done with.
  std::optional<Wanted> wanted_;
  std::function<void(bool)> done_;
  uint64_t asked_ = 0, settled_ = 0;
  bool settling_ = false;

  std::shared_ptr<Link> link_;
  VoiceReassembler voice_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::bluetooth
