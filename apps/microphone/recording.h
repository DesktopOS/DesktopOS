/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A connection to the microphone service
 *   Desktop Microphone Command
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <cstdint>
#include <memory>
#include <microphones.capnp.h>
#include <microphones.rpc.h>
#include <span>
#include <string>
#include <vector>

// The microphone service (services/microphones/microphones.capnp) as plain values, for `mic` and
// the test suite.
namespace desktop::microphone {

struct Microphone {
  std::string identity, name;
};

struct Sound {
  // Each frame's samples, one or two.
  std::span<const int16_t> samples;
  // When the first frame was taken, in microseconds on the monotonic clock, and how many frames
  // came before it.
  uint64_t time = 0, position = 0;
  bool muted = false;
};

struct Format {
  uint32_t rate = 48000, channels = 1, frames = 480;
};

class Recording {
public:
  explicit Recording(base::Executor &executor) : executor_(executor) {}
  ~Recording();
  Recording(const Recording &) = delete;
  Recording &operator=(const Recording &) = delete;

  base::Async<SystemCallError> open();

  // The microphones and the identity of the one recorded from by default, once they differ from
  // `generation`, which is brought up to date; zero reads now.
  base::Async<SystemCallError> list(uint32_t &generation, std::vector<Microphone> &microphones,
                                    std::string &chosen);

  // Records from the microphone `identity` names, or the default with none.
  base::Async<SystemCallError> start(const std::string &identity, const Format &format);

  // Waits for a period, whose samples last until the next call.
  base::Async<SystemCallError> next(Sound &sound);
  base::Async<SystemCallError> stop();

private:
  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Microphones::Client> client_;
  base::Pageset pages_;
  base::Vmar mapping_;
  const uint8_t *memory_ = nullptr;
  uint32_t placeSize_ = 0, places_ = 0, channels_ = 0;
};

// Why recording would not start or stopped, as an end of a sentence.
std::string why(SystemCallError status);
} // namespace desktop::microphone
