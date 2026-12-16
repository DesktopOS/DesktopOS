/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Media keys
 *   Desktop Window Library
 **********************************************************/
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <optional>
#include <utility>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/media.h>

namespace desktop::window {

// Kept by the coroutines below as well as by the session, so it outlives their calls.
struct MediaSession::State {
  State(base::Executor &executor, std::function<void(MediaKey)> pressed)
      : executor(executor), pressed(std::move(pressed)) {}

  base::Executor &executor;
  std::function<void(MediaKey)> pressed;

  // What is so, and what the compositor was last told.
  MediaPlayback wanted = MediaPlayback::kNone;
  MediaPlayback said = MediaPlayback::kNone;

  // Whether tell runs, and whether nothing more is to be said or heard, as once stopped, or once
  // the compositor refused a call.
  bool telling = false;
  bool stopped = false;

  std::optional<base::rpc::Client> transport;
  std::optional<desktop::rpc::Compositor::Client> compositor;

  static base::Task tell(std::shared_ptr<State> state);
  static base::Task listen(std::shared_ptr<State> state);
};

namespace {
::MediaPlayback schemaOf(MediaPlayback playback) {
  switch (playback) {
  case MediaPlayback::kPlaying:
    return ::MediaPlayback::PLAYING;
  case MediaPlayback::kPaused:
    return ::MediaPlayback::PAUSED;
  case MediaPlayback::kNone:
    break;
  }
  return ::MediaPlayback::NONE;
}

std::optional<MediaKey> keyOf(::MediaKey key) {
  switch (key) {
  case ::MediaKey::PLAY_PAUSE:
    return MediaKey::kPlayPause;
  case ::MediaKey::NEXT:
    return MediaKey::kNext;
  case ::MediaKey::PREVIOUS:
    return MediaKey::kPrevious;
  case ::MediaKey::STOP:
    return MediaKey::kStop;
  }
  return std::nullopt;
}
} // namespace

// Tells the compositor what is so until it has been told the latest, reaching it first the first
// time.
base::Task MediaSession::State::tell(std::shared_ptr<State> state) {
  if (!state->transport) {
    auto opened = co_await base::openService(state->executor, "windows");
    if (state->stopped) {
      co_return;
    }
    if (!opened.ok()) {
      base::logWarning("Could not reach the compositor for media keys: %ld.",
                       static_cast<long>(opened.status()));
      state->stopped = true;
      co_return;
    }
    state->transport.emplace(state->executor, opened.handles.service.take(),
                             desktop::rpc::Compositor::kInterfaceId);
    state->compositor.emplace(*state->transport);
    state->transport->start();
    state->executor.spawn(listen(state));
  }
  while (!state->stopped && (state->said != state->wanted)) {
    auto saying = state->wanted;
    auto request = state->compositor->setPlaybackRequest();
    request.setPlayback(schemaOf(saying));
    auto answered = co_await request.send();
    if (state->stopped) {
      co_return;
    }
    if (!answered.ok()) {
      base::logWarning("The compositor refused what plays with %ld.",
                       static_cast<long>(answered.status()));
      state->stopped = true;
      co_return;
    }
    state->said = saying;
  }
  state->telling = false;
}

// Passes on the keys meant for the session until it stops.
base::Task MediaSession::State::listen(std::shared_ptr<State> state) {
  while (!state->stopped) {
    auto answered = co_await state->compositor->mediaKeyRequest().send();
    if (state->stopped || !answered.ok()) {
      co_return;
    }
    if (auto key = keyOf(answered.results().getKey())) {
      state->pressed(*key);
    }
  }
}

MediaSession::MediaSession(base::Executor &executor, std::function<void(MediaKey)> pressed)
    : state_(std::make_shared<State>(executor, std::move(pressed))) {}

MediaSession::~MediaSession() { stop(); }

void MediaSession::report(MediaPlayback playback) {
  state_->wanted = playback;
  if (state_->stopped || state_->telling || (state_->said == playback)) {
    return;
  }
  state_->telling = true;
  state_->executor.spawn(State::tell(state_));
}

void MediaSession::stop() {
  if (std::exchange(state_->stopped, true)) {
    return;
  }
  // Closing the connection is what tells the compositor, and fails the calls waiting.
  if (state_->transport) {
    state_->transport->close();
  }
}
} // namespace desktop::window
