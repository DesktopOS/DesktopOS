/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Which program the media keys control
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// What each player says it plays (Compositor.setPlayback), and which of them a media key goes to:
// one of the program with the keyboard focus, if it has something to play, and otherwise the one
// that started playing last. See services/windows.md, Media keys.
//
// Pure policy, like Activations: a player is whatever the caller names one by, such as its
// connection, and programs are their Loader sessions.
class MediaPlayers {
public:
  using Player = const void *;

  // In the order of MediaPlayback in window.capnp.
  enum class Playback : uint8_t { kNone, kPaused, kPlaying };

  // `player`, which belongs to `program`, has nothing to play, or something paused or playing. One
  // saying it plays while it already does has not started again, so it stays where it was in the
  // order.
  void report(Player player, uint64_t program, Playback playback) {
    if (playback == Playback::kNone) {
      gone(player);
      return;
    }
    auto found = std::ranges::find(players_, player, &Known::player);
    if (found == players_.end()) {
      players_.push_back({player, program, Playback::kPaused, 0});
      found = players_.end() - 1;
    }
    if ((playback == Playback::kPlaying) && (found->playback != Playback::kPlaying)) {
      found->started = ++starts_;
    }
    found->playback = playback;
  }

  // `player`'s connection has closed.
  void gone(Player player) {
    std::erase_if(players_, [player](const Known &known) { return known.player == player; });
  }

  // The players that play now, for pausing them all.
  std::vector<Player> playing() const {
    std::vector<Player> found;
    for (const auto &known : players_) {
      if (known.playback == Playback::kPlaying) {
        found.push_back(known.player);
      }
    }
    return found;
  }

  // The player a key goes to while the program `focused` has the keyboard focus, zero for none, or
  // null when there is none. One that has played nothing yet gets keys only with the focus.
  Player chosen(uint64_t focused) const {
    const Known *best = nullptr;
    auto better = [&best, focused](const Known &known) {
      if (!best) {
        return true;
      }
      auto has = focused && (known.program == focused);
      auto had = focused && (best->program == focused);
      return (has != had) ? has : (known.started > best->started);
    };
    for (const auto &known : players_) {
      if ((known.started || (focused && (known.program == focused))) && better(known)) {
        best = &known;
      }
    }
    return best ? best->player : nullptr;
  }

private:
  struct Known {
    Player player;
    uint64_t program;
    Playback playback;

    // Counts starts across every player, so the largest started last; zero for one that has not
    // played.
    uint64_t started;
  };

  std::vector<Known> players_;
  uint64_t starts_ = 0;
};
} // namespace desktop::compositor
