/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Holding the machine awake
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/power.h>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The holds programs have taken with Power.hold, and what they keep awake. Pure bookkeeping, as the
// bar's battery is: the service makes the event pairs and watches them, and the compositor says
// which programs show a window. See services/power.md#holding-the-machine-awake.
namespace desktop::power {

class Holds {
public:
  // The longest reason, in bytes, and the most holds one program may have at once.
  static constexpr size_t kLongestReason = 160;
  static constexpr size_t kMostPerProgram = 16;

  struct Hold {
    uint64_t identifier = 0;
    // The program's Loader session, which the compositor names its windows' programs by.
    uint64_t session = 0;
    Holder holder;
  };

  // Whether `session` may take another hold.
  bool room(uint64_t session) const {
    return std::ranges::count(holds_, session, &Hold::session) < kMostPerProgram;
  }

  // Records a hold and returns the number that releases it.
  uint64_t add(uint64_t session, HoldKind kind, std::string reason, std::string application,
               uint64_t since) {
    Hold hold;
    hold.identifier = ++next_;
    hold.session = session;
    hold.holder = {.application = std::move(application),
                   .reason = std::move(reason),
                   .since = since,
                   .kind = kind,
                   .inEffect = kind == HoldKind::kMachine || showing(session)};
    holds_.push_back(std::move(hold));
    return next_;
  }

  // Forgets a hold. False if there was none.
  bool remove(uint64_t identifier) {
    return std::erase_if(holds_, [identifier](const Hold &hold) {
             return hold.identifier == identifier;
           }) != 0;
  }

  // The programs holding the display, each once and in order, for the compositor to watch.
  std::vector<uint64_t> displaySessions() const {
    std::vector<uint64_t> sessions;
    for (const auto &hold : holds_) {
      if (hold.holder.kind == HoldKind::kDisplay) {
        sessions.push_back(hold.session);
      }
    }
    std::ranges::sort(sessions);
    sessions.erase(std::unique(sessions.begin(), sessions.end()), sessions.end());
    return sessions;
  }

  // Which of those show a window, as the compositor last said. True if a display hold's effect
  // changed.
  bool show(std::span<const uint64_t> sessions) {
    showing_.assign(sessions.begin(), sessions.end());
    auto changed = false;
    for (auto &hold : holds_) {
      if (hold.holder.kind == HoldKind::kDisplay) {
        auto effect = showing(hold.session);
        changed |= effect != hold.holder.inEffect;
        hold.holder.inEffect = effect;
      }
    }
    return changed;
  }

  // Whether any hold in effect keeps the machine from sleeping when idle: every kind does.
  bool awake() const {
    return std::ranges::any_of(holds_, [](const Hold &hold) { return hold.holder.inEffect; });
  }

  // The programs with a hold in effect, each once and in order: the ones Power ranks as in use.
  std::vector<uint64_t> effectSessions() const {
    std::vector<uint64_t> sessions;
    for (const auto &hold : holds_) {
      if (hold.holder.inEffect) {
        sessions.push_back(hold.session);
      }
    }
    std::ranges::sort(sessions);
    sessions.erase(std::unique(sessions.begin(), sessions.end()), sessions.end());
    return sessions;
  }

  // Whether `session` has a hold, in effect or not.
  bool holds(uint64_t session) const {
    return std::ranges::contains(holds_, session, &Hold::session);
  }

  // The holds, oldest first.
  std::vector<Holder> holders() const {
    std::vector<Holder> listed;
    for (const auto &hold : holds_) {
      listed.push_back(hold.holder);
    }
    return listed;
  }

  bool empty() const { return holds_.empty(); }

private:
  bool showing(uint64_t session) const { return std::ranges::contains(showing_, session); }

  std::vector<Hold> holds_;
  std::vector<uint64_t> showing_;
  uint64_t next_ = 0;
};

} // namespace desktop::power
