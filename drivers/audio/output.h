/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A device that plays, as its driver serves it
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/system/systemcall.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

// The AudioOutput interface (drivers/audio.capnp) for a driver that copies what it plays out of the
// shared pool: its connections, the one session a device has, the pool, its leases, and the periods
// submitted. The driver lists its outputs, starts and stops them, and takes frames as the hardware
// has room for them. See drivers/audio.md#shared-pcm-buffers.
namespace desktop::audio_output {

// Stereo signed 16-bit samples.
constexpr uint32_t kFrameBytes = 4;

using Kind = ::AudioOutput::OutputKind;

struct Output {
  std::string identifier, name, identity;
  Kind kind = Kind::BUILT_IN;
  bool operator==(const Output &) const = default;
};

// What a device plays: the rates AudioOutput.info answers, and how long before it is played the
// driver takes what was submitted, which AudioOutput.configure answers in frames.
struct Limits {
  std::vector<uint32_t> rates;
  std::chrono::microseconds reserve{0};
};

// The hardware half, which the driver has. The three calls never overlap, and stopPlayback follows
// each preparePlayback that succeeded, whether or not it was started.
class Player {
public:
  virtual ~Player() = default;
  // Readies `output`, one OutputDevice::publish listed, to play at `rate`. Nothing plays yet.
  virtual base::Async<SystemCallError> preparePlayback(const std::string &output,
                                                       uint32_t rate) = 0;
  // Starts playing what OutputDevice::take gives.
  virtual base::Async<SystemCallError> startPlayback() = 0;
  virtual base::Async<bool> stopPlayback() = 0;
  // More was submitted, between startPlayback and stopPlayback.
  virtual void submitted() = 0;
};

class OutputDevice {
public:
  // The periods a session may have submitted or be filling at once, and the most frames one holds.
  // A period may be of any length up to that.
  static constexpr uint32_t kPeriods = 8, kPeriodFrames = 1024;

  OutputDevice(base::Executor &executor, Player &player);
  ~OutputDevice();

  // What the device plays and its outputs, in the order it prefers them.
  void describe(Limits limits) { limits_ = std::move(limits); }
  void publish(std::vector<Output> outputs);

  // A caller opened the device.
  void connect(base::Channel client);

  // How many frames were submitted and not yet taken.
  uint32_t waiting() const { return static_cast<uint32_t>(submitted_ - taken_); }
  // Copies the next `frames` frames into `into`, with silence for those not submitted yet. How many
  // were submitted, which `played` is told once they have been.
  uint32_t take(int16_t *into, uint32_t frames);
  // The next `frames` of the frames taken were played, which completes the periods they end.
  void played(uint32_t frames);

  // The device is gone: every call fails from now on.
  void shutdown();

private:
  class Connection;
  static constexpr uint32_t kPlaceBytes = kPeriodFrames * kFrameBytes;
  struct Period {
    uint64_t lease = 0;
    // The count of frames submitted in the session as this one ends, how many it has, and the
    // silence that played before it.
    uint64_t end = 0;
    uint32_t frames = 0;
    uint32_t late = 0;
    bool leased = false, busy = false, done = false, canceled = false;
  };

  base::Async<SystemCallError> configure(Connection &connection, const std::string &output,
                                         uint32_t rate);
  base::Async<SystemCallError> start(Connection &connection);
  base::Async<SystemCallError> stop(Connection &connection);
  // Cancels what the session submitted and takes its memory back.
  void retire();

  base::Executor &executor_;
  Player &player_;
  Limits limits_;
  std::vector<Output> outputs_;
  uint32_t generation_ = 1;
  bool dead_ = false;
  std::vector<std::unique_ptr<Connection>> connections_;
  // Told when the list changes, periods complete, a connection closes and the device goes.
  base::Waiters changed_;

  // Held while a session is configured, starts or stops.
  base::AsyncMutex changes_;
  // The session: whose it is, whether it plays, its memory, its periods, those of them submitted in
  // order, and its frames submitted, taken and played.
  Connection *owner_ = nullptr;
  bool accepting_ = false, running_ = false;
  base::Pageset pages_;
  base::Vmar mapping_;
  const uint8_t *memory_ = nullptr;
  std::array<Period, kPeriods> periods_{};
  std::deque<uint32_t> queue_;
  uint64_t submitted_ = 0, taken_ = 0, played_ = 0;
  // The silence taken since the last frame submitted.
  uint32_t silence_ = 0;
  // Leases never repeat while the device is bound.
  uint64_t nextLease_ = 0;
};
} // namespace desktop::audio_output
