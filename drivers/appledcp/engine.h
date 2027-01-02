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

  // Whether its display is plugged in, rather than the built-in one.
  bool external = false;

  // The display's registers, which it drives itself, and the one it writes its use of memory's
  // bandwidth to, in a window of its own that is the last.
  std::vector<Window> windows;
  uint64_t scratch = 0;
  uint64_t clock = 0;
};

// The coprocessor that runs a display, the built-in one or the HDMI port's, and what it is asked to
// do. Everything runs on
// the executor's thread. It is made once for a device and never destroyed, since what waits for its
// messages refers to it. See drivers/README.md#a-macs-built-in-display.
class Engine {
public:
  Engine(base::Executor &executor, Description description, base::Device device,
         rtkit::Companion mailbox);

  // Takes the coprocessor from the boot loader, which leaves it running and the built-in display
  // lit: first the coprocessor, after which its other endpoints can be opened, and then the
  // display. False if it does not do as it is asked, for the reason failure() gives.
  base::Async<bool> wake();
  base::Async<bool> start();

  // One of its other endpoints; see rtkit::Coprocessor.
  bool open(uint32_t endpoint, std::function<void(uint64_t)> taker) {
    return coprocessor_.open(endpoint, std::move(taker));
  }
  void send(uint32_t endpoint, uint64_t message) { coprocessor_.send(endpoint, message); }

  // What the display can show; see parseModes. Nothing for one that is not plugged in.
  const std::vector<Mode> &modes() const { return modes_; }

  // Whether there is a display, by what the coprocessor said last. One that is being turned on may
  // come and go, and is not gone().
  bool connected() const { return connected_; }
  bool gone() const { return !connected_ && !turning_; }

  // Turns the display on, in a mode, and off. A display that is plugged in may be gone by the time
  // it is on, for which the answer is false though nothing failed.
  base::Async<bool> turnOn(const Mode &mode);
  base::Async<bool> turnOff();

  // A picture of 32 bits a pixel, in eight or ten a component, and the row of the display its first
  // is on. What of the display it leaves out is black.
  struct Picture {
    uint64_t address = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t top = 0;
    bool tenBits = false;
  };

  // Shows a picture from the next vertical update, and returns once it is on the screen and the one
  // before it is not. With `light`, what lightFor gives, the panel's light changes with it; without
  // a picture, that alone. One at a time. A display that is unplugged shows it no more, and is not
  // waited for.
  base::Async<bool> show(const std::optional<Picture> &picture, std::optional<uint32_t> light);

  // How bright the coprocessor last said the panel is, in cd/m².
  std::optional<uint32_t> nits() const { return nits_; }

  // Whether it asks for the light to be given again, as it does when the panel comes back on.
  bool wantsLight() const { return wantsLight_; }

  const std::string &failure() const { return failure_; }

  // Waits for something to become so for so many microseconds, and says whether it did. It is
  // looked at whenever the coprocessor has said something or notify() is called.
  base::Async<bool> within(std::function<bool()> reached, uint64_t patience);

  // The same for as long as it takes. False once the coprocessor is lost.
  base::Async<bool> become(std::function<bool()> reached);
  void notify() { changed_.notify(); }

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
  // False if it did not return, and if it failed where it is `needed`.
  base::Async<bool> command(const char *name, std::vector<uint8_t> input, size_t outputSize,
                            uint64_t patience, const char *what, bool needed = false);
  base::Async<bool> until(std::function<bool()> reached, uint64_t patience, const char *what);
  base::Async<bool> choose(const Mode &mode);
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

  // Whether a display that is plugged in is being turned on, when it comes and goes for a moment.
  bool turning_ = false;
  bool cleared_ = false;
  uint32_t shown_ = 0;
  std::string failure_;
  std::function<void()> failed_;
};
} // namespace desktop::apple_dcp
