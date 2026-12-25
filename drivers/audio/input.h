/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A device that records, as its driver serves it
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/places.h>
#include <base/system/systemcall.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The AudioInput interface (drivers/audio.capnp) for the drivers that record: its connections, the
// one session a device has, and the memory its caller reads. A driver lists its inputs, starts and
// stops them, and hands over each period as it arrives. See drivers/audio.md#recording.
namespace desktop::audio_input {

// Stereo signed 16-bit samples.
constexpr uint32_t kFrameBytes = 4;

using Kind = ::AudioInput::InputKind;

struct Input {
  std::string identifier, name, identity;
  Kind kind = Kind::WIRED;
  bool operator==(const Input &) const = default;
};

// What a device records, in the terms AudioInput.info answers.
struct Limits {
  std::vector<uint32_t> rates;
  uint32_t minFrames = 0, maxFrames = 0;
};

// The hardware half, which the driver has. The two calls never overlap, and stop follows each start
// that succeeded unless InputDevice::ended said the recording ended by itself.
class Recorder {
public:
  virtual ~Recorder() = default;
  // Starts `input`, one InputDevice::publish listed, recording periods of `frames`, each of which
  // then goes to InputDevice::deliver.
  virtual base::Async<SystemCallError> startRecording(const std::string &input, uint32_t rate,
                                                      uint32_t frames) = 0;
  virtual base::Async<bool> stopRecording() = 0;
};

class InputDevice {
public:
  InputDevice(base::Executor &executor, Recorder &recorder);
  ~InputDevice();

  // What the device records and its inputs, in the order it prefers them.
  void describe(Limits limits) { limits_ = std::move(limits); }
  void publish(std::vector<Input> inputs);

  // A caller opened the device.
  void connect(base::Channel client);

  // A period arrived: `samples`, whose first was taken at `time` on the monotonic clock in
  // microseconds. `lost` frames before it never did.
  void deliver(const void *samples, uint64_t time, uint64_t lost = 0);
  // The recording ended by itself, with `status`, and the hardware is stopped.
  void ended(SystemCallError status);
  // The device is gone: every call fails from now on.
  void shutdown();
  // The device goes for good, and every connection closes. Kept until finished, since calls may
  // still be in flight.
  void close();
  bool finished() const;

private:
  class Connection;
  struct Period {
    uint32_t place = 0;
    uint64_t time = 0, position = 0;
  };
  // One being read and the rest waiting, so a caller may be late by seven periods.
  static constexpr uint32_t kPlaces = 8;

  base::Async<SystemCallError> start(Connection &connection, const std::string &input,
                                     uint32_t rate, uint32_t frames);
  base::Async<bool> stop(Connection &connection);

  base::Executor &executor_;
  Recorder &recorder_;
  Limits limits_;
  std::vector<Input> inputs_;
  uint32_t generation_ = 1;
  bool dead_ = false;
  std::vector<std::unique_ptr<Connection>> connections_;
  // Told when the list changes, a period arrives, a session ends, a connection closes and the
  // device goes.
  base::Waiters changed_;

  // Held while a session starts or stops.
  base::AsyncMutex changes_;
  // The session: whose it is, its memory, and what it holds. `over_` says why it ended by itself.
  Connection *owner_ = nullptr;
  uint32_t frames_ = 0;
  uint64_t position_ = 0;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;
  base::Places<Period, kPlaces> periods_;
  SystemCallError over_ = SystemCallError::kSuccess;
};
} // namespace desktop::audio_input
