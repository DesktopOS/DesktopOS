/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's display coprocessor
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../rtkit/coprocessor.h"
#include "attributes.h"
#include "calls.h"
#include "messages.h"

#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace desktop::apple_dcp {
// Memory the coprocessor reaches, mapped here while this lasts.
struct Memory {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *bytes = nullptr;
  uint64_t address = 0;
  size_t size = 0;
};

// Throws if there is none. The coprocessor and the display see what the processors' caches hold.
Memory allocate(const base::Device &device, size_t size);

// A window of registers, by its physical address.
struct Window {
  uint64_t address = 0;
  uint64_t size = 0;
};

// What the devicetree says of the coprocessor.
struct Description {
  std::string name;

  // The display's registers, which it drives itself, and the one it writes its use of memory's
  // bandwidth to, in a window of its own that is the last.
  std::vector<Window> windows;
  uint64_t scratch = 0;
  uint64_t clock = 0;
};

// The coprocessor that runs the built-in display, and what it is asked to do. Everything runs on
// the executor's thread. It is made once for a device and never destroyed, since what waits for its
// messages refers to it. See drivers/README.md#a-macs-built-in-display.
class Engine {
public:
  Engine(base::Executor &executor, Description description, base::Device device,
         rtkit::Companion mailbox);

  // Takes the coprocessor from the boot loader, which leaves it running and the screen lit. False
  // if it does not do as it is asked, for the reason failure() gives.
  base::Async<bool> start();

  // What the display can show; see parseModes.
  const std::vector<Mode> &modes() const { return modes_; }

  // Turns the display on, in a mode, and off.
  base::Async<bool> turnOn(const Mode &mode);
  base::Async<bool> turnOff();

  // A picture of 32 bits a pixel, and the row of the display its first is on.
  struct Picture {
    uint64_t address = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t top = 0;
  };

  // Shows a picture from the next vertical update, and returns once it is on the screen and the one
  // before it is not. With `light`, what lightFor gives, the panel's light changes with it; without
  // a picture, that alone. One at a time.
  base::Async<bool> show(const std::optional<Picture> &picture, std::optional<uint32_t> light);

  // How bright the coprocessor last said the panel is, in cd/m².
  std::optional<uint32_t> nits() const { return nits_; }

  // Whether it asks for the light to be given again, as it does when the panel comes back on.
  bool wantsLight() const { return wantsLight_; }

  const std::string &failure() const { return failure_; }

  // Calls `failed` if the coprocessor stops doing as it is asked, which is for good.
  void onFailure(std::function<void()> failed) { failed_ = std::move(failed); }

private:
  // What it has asked for: memory, or registers, which have none.
  struct Given {
    base::Pageset pages;
    uint64_t address = 0;
    uint64_t size = 0;
  };

  template <typename Input> static std::vector<uint8_t> bytesOf(const Input &input) {
    static_assert(std::is_trivially_copyable_v<Input>);
    auto at = reinterpret_cast<const uint8_t *>(&input);
    return {at, at + sizeof(input)};
  }

  base::Async<std::optional<std::vector<uint8_t>>>
  call(const char *name, std::vector<uint8_t> input, size_t outputSize, uint64_t patience);

  // Calls a function whose output's last number says whether it failed, which goes to the log.
  // False only if it did not return.
  base::Async<bool> command(const char *name, std::vector<uint8_t> input, size_t outputSize,
                            uint64_t patience, const char *what);
  base::Async<bool> until(std::function<bool()> reached, uint64_t patience, const char *what);
  base::Async<bool> submit(SubmitSwap &swap);
  base::Task beat();

  rtkit::Host host();
  bool handle(unsigned number, std::span<const uint8_t> input, std::span<uint8_t> output);
  void setUp(size_t step);
  void answerAfter(const char *name);
  std::optional<Given> give(uint64_t size);
  uint32_t keep(Given given);
  bool takeAttributes(const char *name);
  void fail(std::string why);

  base::Executor &executor_;
  Description description_;
  base::Device device_;
  Memory shared_;
  rtkit::Coprocessor coprocessor_;
  Calls calls_;
  base::Waiters changed_;

  // How many wait for something to change, and whether the timer that has them look again runs.
  size_t waiting_ = 0;
  bool beating_ = false;

  // By the number the coprocessor is told.
  std::map<uint32_t, Given> given_;

  // What RTKit was given, for its logs.
  std::vector<Memory> logs_;

  std::vector<uint8_t> attributes_;
  std::vector<Mode> modes_;
  uint64_t lightScale_ = 65536;
  std::optional<uint32_t> nits_;
  bool wantsLight_ = false;
  bool connected_ = false;
  bool cleared_ = false;
  uint32_t shown_ = 0;
  std::string failure_;
  std::function<void()> failed_;
};
} // namespace desktop::apple_dcp
