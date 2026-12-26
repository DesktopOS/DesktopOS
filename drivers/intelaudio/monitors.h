/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monitors' sound over the display engine's codec
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <displayaudio.capnp.h>
#include <displayaudio.rpc.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../hda/commands.h"
#include "common.h"
#include "displaycodec.h"

namespace desktop::intelaudio {

// The monitors the controller can play to: the display's driver, which powers their codec and says
// which are lit (drivers/displayaudio.capnp), the controller's HD Audio link to that codec, and
// the codec. The caller has one stream of its own to feed it, whose link side it runs while this is
// open. See drivers/intelaudio/README.md#monitors.
class Monitors final : DisplayCodec::Link {
public:
  struct Monitor {
    uint8_t port = 0;
    std::string name;
    std::string model;
    // Which lighting of it this is.
    uint32_t lit = 0;
    bool operator==(const Monitor &) const = default;
  };
  // The controller's registers; its HD Audio link's block in the multi-link capability; and
  // hda::CommandRings::kBytes of memory it reaches at `address`.
  struct Controller {
    volatile uint8_t *registers = nullptr;
    volatile uint8_t *link = nullptr;
    uint8_t *pages = nullptr;
    uint64_t address = 0;
  };

  // `changed` is told when the monitors change.
  Monitors(base::Executor &executor, std::string name, const Controller &controller,
           std::function<void()> changed);

  // Whether a block of the multi-link capability is the display codec's link.
  static bool isLink(volatile uint8_t *block);

  // Follows the display's driver, now or whenever there is one, for as long as this lasts.
  base::Task follow();

  // The monitors that are lit and take sound.
  const std::vector<Monitor> &lit() const { return lit_; }

  // The codec woken and powered, and the link's stream of `tag` taken from the controller. Always
  // true, here and in play; each throws where it fails.
  base::Async<bool> open(uint8_t tag);
  // That stream to the monitor on `port`, again each time it is lit anew.
  base::Async<bool> play(uint8_t port, uint8_t tag);
  // The stream ended, and with close the codec and link down, which take whatever has failed.
  // Always true.
  base::Async<bool> stop();
  base::Async<bool> close();
  bool isOpen() const { return open_; }

  // The controller came out of reset, with every link powered: this one down.
  void reset();
  // The controller interrupted.
  void interrupt();
  // The controller is given up on.
  void abandon();

private:
  // A connection to the display's driver, kept by whoever waits on it.
  struct Display {
    Display(base::Executor &executor, base::Channel channel);
    base::rpc::Client transport;
    rpc::DisplayAudio::Client client;
  };

  template <typename T> T read(volatile uint8_t *base, size_t offset) const {
    return *reinterpret_cast<volatile const T *>(base + offset);
  }
  template <typename T> void write(volatile uint8_t *base, size_t offset, T value) {
    *reinterpret_cast<volatile T *>(base + offset) = value;
  }

  base::Async<uint32_t> send(uint8_t node, uint16_t verb, uint16_t payload) override;
  base::Async<bool> pause(uint64_t microseconds) override;

  // The codec's power, from the display's driver. False if it has none to give now.
  base::Async<bool> power(bool on, bool wake);
  void powerLink(bool on);
  // The link and the codec up, once the codec has power.
  base::Async<bool> bringUp(uint8_t tag);
  template <typename Done> base::Async<bool> waitFor(uint64_t microseconds, Done done);

  base::Executor &executor_;
  std::string name_;
  Controller controller_;
  std::function<void()> changed_;
  hda::CommandRings rings_;
  DisplayCodec codec_;
  std::shared_ptr<Display> display_;
  std::vector<Monitor> lit_;
  bool open_ = false;
  // The display's driver went while the codec was open, and its power with it.
  bool lost_ = false;
};
} // namespace desktop::intelaudio
