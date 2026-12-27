/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's sound card
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "virtio.h"
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace desktop::vms::worker::virtio {

inline constexpr uint32_t kSound = 25;

// A sound card (virtio 1.2, 5.14) that plays one stream and records nothing. What Linux plays goes
// to the host's Audio service, as any program's does, which mixes and converts it. Requests are
// taken under the machine's lock, and the stream is played outside it, on a thread of the card's
// own: a buffer goes back to Linux once the service has read it, which is how Linux keeps time.
// Where the host has no output, buffers go back at the pace they would have been played at. See
// services/vms.md#sound.
class Sound : public Device {
public:
  Sound(Memory &memory, std::function<void()> raise, std::mutex &lock);
  ~Sound() override;

  // Whether Linux plays; under the machine's lock.
  bool playing() const { return playing_; }

  // A saved guest goes on playing where it stopped, but for the buffers it had queued, which it is
  // given back as played.
  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;
  bool settle(std::unique_lock<std::mutex> &held) override;

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;

private:
  // How the stream is played, as Linux last set it. A rate of zero is none.
  struct Format {
    uint32_t rate = 0;
    uint32_t channels = 0;
    // Linux queues short buffers, so what it plays is to be heard soon.
    bool interactive = false;
    uint32_t frame() const { return channels * 2; }
  };

  // A buffer Linux queued: how much of its samples has been taken to be played, and whether it has
  // gone back.
  struct Piece {
    Chain chain;
    size_t taken = 0;
    bool given = false;
  };

  // Samples taken from a buffer: how many bytes, and the buffer, if they are its last.
  struct Taken {
    size_t bytes = 0;
    std::shared_ptr<Piece> finished;
  };

  // Everything here runs under the machine's lock.
  //
  // Carries out a request of the control queue, and writes its answer.
  uint32_t control(Chain &chain);
  uint32_t set(const Chain &chain);
  void begin();
  void end();
  // Gives a buffer back as played, with `ahead` bytes that have yet to be heard.
  void give(Piece &piece, uint32_t ahead);
  void giveAll();
  // Wakes the card's thread.
  void tell();

  // And these on the card's thread.
  //
  // Plays what Linux queues until the turn `turn` of its playing ends.
  base::Task play(uint64_t turn);
  // Through the Audio service, until the turn ends, or false once the service will not.
  base::Async<bool> sound(uint64_t turn, Format format);
  // Unheard, until the turn ends, or true after `time`.
  base::Async<bool> pass(uint64_t turn, Format format, std::chrono::nanoseconds time);
  bool current(uint64_t turn, Format &format);
  // Takes whole frames from what is queued, up to `room` bytes of them, into `to` if it is not
  // null.
  Taken take(uint64_t turn, const Format &format, void *to, size_t room);
  // Gives a buffer taken to its end back, and those before it.
  void finish(const Taken &taken, uint32_t ahead);

  std::mutex &lock_;

  // Under lock_.
  Format format_;
  bool playing_ = false;
  // Which time Linux plays: what plays an earlier one ends.
  uint64_t turn_ = 0;
  std::deque<std::shared_ptr<Piece>> pieces_;

  base::Executor executor_;
  // On the card's thread: notified as Linux queues more, and as it stops, and how often it was.
  base::Waiters queued_;
  uint64_t told_ = 0;
  std::thread thread_;
};
} // namespace desktop::vms::worker::virtio
