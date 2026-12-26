/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   High Definition Audio codec commands
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace desktop::hda {

// An HD Audio controller's command rings: the CORB, which takes verbs to the codecs on its link,
// and the RIRB, which brings their responses. For every driver of such a controller. A verb waits
// for its response by polling; a codec's unsolicited responses are taken with it, and by `take`
// from the controller's interrupt.
class CommandRings {
public:
  // The memory the rings take: a page each, the CORB's first.
  static constexpr size_t kBytes = 2 * 4096;

  // `pages` is that memory, which the controller reaches at `address`. `name` begins what the log
  // says.
  CommandRings(base::Executor &executor, std::string name, volatile uint8_t *registers,
               uint8_t *pages, uint64_t address)
      : executor_(executor), name_(std::move(name)), registers_(registers), pages_(pages),
        address_(address) {}
  CommandRings(const CommandRings &) = delete;
  CommandRings &operator=(const CommandRings &) = delete;

  // Told of each unsolicited response as it is taken, and the codec it came from.
  std::function<void(uint8_t codec, uint32_t response)> unsolicited;

  // The rings emptied and started, on a controller out of reset. Always true; throws where the
  // controller does not take them.
  base::Async<bool> start();
  // Stopped, which `stopped` says once a transfer under way has ended.
  void stop();
  bool stopped() const;
  // Stopped for good: a verb waiting or sent from now on throws.
  void abandon() { gone_ = true; }

  // Takes every response written since the last time. Throws if the rings failed.
  void take();
  // Acknowledges the ring's interrupt, and takes what it brought, if it was raised.
  void interrupt();

  // A verb of four bits with 16 of payload, or of twelve with eight, and its response. One at a
  // time. Throws if none comes.
  base::Async<uint32_t> send(uint8_t codec, uint8_t node, uint16_t verb, uint16_t payload);

private:
  template <typename T> T read(size_t offset) const {
    return *reinterpret_cast<volatile const T *>(registers_ + offset);
  }
  template <typename T> void write(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(registers_ + offset) = value;
  }
  uint16_t setSize(size_t offset);

  base::Executor &executor_;
  std::string name_;
  volatile uint8_t *registers_;
  uint8_t *pages_;
  uint64_t address_;
  uint16_t commands_ = 0;
  uint16_t responses_ = 0;
  uint16_t written_ = 0;
  uint16_t taken_ = 0;
  // The codec a verb waits for, and its response.
  uint8_t asked_ = 0;
  std::optional<uint32_t> reply_;
  bool gone_ = false;
};
} // namespace desktop::hda
