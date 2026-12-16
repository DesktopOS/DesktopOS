/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Media keys
 *   Desktop Window Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>

// The client side of the keyboard's media keys (Compositor.setPlayback and mediaKey in
// services/compositor/window.capnp). See services/windows.md#media-keys.
namespace desktop::base {
class Executor;
}

namespace desktop::window {

// Whether a program has something to play, and plays it now; MediaPlayback in window.capnp.
enum class MediaPlayback : uint8_t {
  kNone,
  // It could play but does not: paused, stopped or at its end.
  kPaused,
  kPlaying,
};

enum class MediaKey : uint8_t {
  kPlayPause,
  kNext,
  kPrevious,
  // Stop playing and go back to the start.
  kStop,
};

// What a program plays, as the media keys find it: it reports whether it plays, and hears the keys
// meant for it. The keys go to the program with the focus, if it has something to play, and
// otherwise to the one that started playing last. A program that plays several things a person
// controls apart has one for each.
//
// Belongs to the executor's thread, and the program needs `windows`. It reaches the compositor only
// once it has something to play.
class Export MediaSession {
public:
  // `pressed` is called on the executor's thread for each key, and does what it can of it. It may
  // report, and may stop this, but not destroy it.
  MediaSession(base::Executor &executor, std::function<void(MediaKey)> pressed);
  ~MediaSession();
  MediaSession(const MediaSession &) = delete;
  MediaSession &operator=(const MediaSession &) = delete;

  // Says what is so from now on. Repeating what was last said does nothing.
  void report(MediaPlayback playback);

  // Lets go of the keys and hears no more of them. Call it, or destroy this, before the executor
  // drains for the last time.
  void stop();

private:
  struct State;
  std::shared_ptr<State> state_;
};
} // namespace desktop::window
