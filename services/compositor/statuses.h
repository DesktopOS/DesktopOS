/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What windows say they are doing
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <window/status.h>

namespace desktop::compositor {

// A status as a mark shows it, which leaves out what it says, so a frame is drawn again only when
// its mark looks different.
struct StatusMark {
  window::StatusState state = window::StatusState::kNone;
  // Progress in sixteenths, or negative for none, as finely as a mark shows it.
  int8_t sixteenths = -1;

  std::optional<float> progress() const {
    return sixteenths < 0 ? std::nullopt : std::optional(static_cast<float>(sixteenths) / 16);
  }
  bool operator==(const StatusMark &) const = default;
};

// Each window's status (Window.setStatus), and what becomes of it as a person looks at the window.
// See services/status.md.
//
// Pure policy, like Activations: windows are their identifiers, whether a person is looking at one
// is passed in, and times are microseconds on the monotonic clock.
class Statuses {
public:
  struct Held {
    // What the window said, and whether its program may interrupt.
    window::Status asked;
    bool interrupts = false;

    // Names it while it stays the same but for a working one's progress and line, and when it
    // began.
    uint64_t serial = 0;
    uint64_t since = 0;

    // As it is shown: a time-critical status of a program that may not interrupt only waits.
    window::StatusState state() const {
      return asked.state == window::StatusState::kCritical && !interrupts
                 ? window::StatusState::kWaiting
                 : asked.state;
    }
    window::Status shown() const {
      auto status = asked;
      status.state = state();
      if (status.state != window::StatusState::kWorking) {
        status.progress.reset();
      }
      if (status.state != window::StatusState::kCritical) {
        status.kind = window::StatusKind::kOther;
        status.actions.clear();
      }
      return status;
    }
  };

  // Takes what `window` says, in place of what it said before, and gives the state it is taken as:
  // none for one that only says there is something to see while a person is `looking` at the
  // window.
  window::StatusState set(uint32_t window, window::Status status, bool looking, bool interrupts,
                          uint64_t now) {
    // Behind what a person is asked, which shows in its place.
    auto &into = asked_.contains(window) ? behind_ : held_;
    if (status.state == window::StatusState::kNone ||
        (looking && window::endsOnceSeen(status.state))) {
      if (into.erase(window)) {
        changed();
      }
      return window::StatusState::kNone;
    }
    // Whole hundredths, so work that reports each byte does not wake everything following it.
    if (status.progress) {
      status.progress = std::round(*status.progress * 100) / 100;
    }
    auto found = into.find(window);
    if (found != into.end() && found->second.asked == status &&
        found->second.interrupts == interrupts) {
      return found->second.state();
    }
    auto &held = into[window];
    auto goesOn = held.asked.state == window::StatusState::kWorking &&
                  status.state == window::StatusState::kWorking;
    if (!goesOn) {
      held.serial = nextSerial_++;
      held.since = now;
    }
    held.asked = std::move(status);
    held.interrupts = interrupts;
    changed();
    return held.state();
  }

  // The desktop has something to ask a person for `window`'s program, `line`, which shows as
  // waiting for them in place of what the program says, until it is answered.
  void ask(uint32_t window, std::string line, uint64_t now) {
    if (asked_.insert(window).second) {
      if (auto own = held_.extract(window)) {
        behind_.insert(std::move(own));
      }
    }
    auto &held = held_[window];
    if (held.serial && held.asked.line == line) {
      return;
    }
    held = {};
    held.asked.state = window::StatusState::kWaiting;
    held.asked.line = std::move(line);
    held.serial = nextSerial_++;
    held.since = now;
    changed();
  }

  // Nothing is left to ask for `window`, which shows what its program says again.
  void answered(uint32_t window) {
    if (!asked_.erase(window)) {
      return;
    }
    held_.erase(window);
    if (auto own = behind_.extract(window)) {
      held_.insert(std::move(own));
    }
    changed();
  }

  // Whether what `window` shows is something the desktop asks.
  bool asking(uint32_t window) const { return asked_.contains(window); }

  // A person looked at `window`. True if that took its status away.
  bool look(uint32_t window) {
    auto found = held_.find(window);
    if (found == held_.end() || !window::endsOnceSeen(found->second.asked.state)) {
      return false;
    }
    forget(window);
    return true;
  }

  // A person dismissed the time-critical status `serial` of `window`, which takes it away. False if
  // that is no longer its status.
  bool dismiss(uint32_t window, uint64_t serial) {
    auto found = held_.find(window);
    if (found == held_.end() || found->second.serial != serial ||
        found->second.state() != window::StatusState::kCritical) {
      return false;
    }
    forget(window);
    return true;
  }

  // Whether the status `serial` of `window` is still its status and shows a button named `action`.
  bool offers(uint32_t window, uint64_t serial, std::string_view action) const {
    const auto *held = of(window);
    return held && held->serial == serial && held->state() == window::StatusState::kCritical &&
           std::ranges::find(held->asked.actions, action, &window::StatusAction::id) !=
               held->asked.actions.end();
  }

  // Whether `window`'s program may interrupt changed.
  void permit(uint32_t window, bool interrupts) {
    auto &own = asked_.contains(window) ? behind_ : held_;
    auto found = own.find(window);
    if (found == own.end() || std::exchange(found->second.interrupts, interrupts) == interrupts) {
      return;
    }
    if (found->second.asked.state == window::StatusState::kCritical) {
      changed();
    }
  }

  // The window's status ended, as it does with the window.
  void forget(uint32_t window) {
    asked_.erase(window);
    behind_.erase(window);
    if (held_.erase(window)) {
      changed();
    }
  }

  const Held *of(uint32_t window) const {
    auto found = held_.find(window);
    return found == held_.end() ? nullptr : &found->second;
  }

  StatusMark markOf(uint32_t window) const {
    const auto *held = of(window);
    if (!held) {
      return {};
    }
    StatusMark mark{held->state(), -1};
    if (mark.state == window::StatusState::kWorking && held->asked.progress) {
      mark.sixteenths = static_cast<int8_t>(std::lround(*held->asked.progress * 16));
    }
    return mark;
  }

  // In the order the windows were made, which their identifiers follow.
  const std::map<uint32_t, Held> &all() const { return held_; }

  // Changes with anything a listing of them shows.
  uint32_t generation() const { return generation_; }

private:
  void changed() { ++generation_; }

  // What each window shows; the windows for which that is something the desktop asks; and what the
  // programs of those say meanwhile.
  std::map<uint32_t, Held> held_;
  std::set<uint32_t> asked_;
  std::map<uint32_t, Held> behind_;
  uint64_t nextSerial_ = 1;
  uint32_t generation_ = 1;
};

} // namespace desktop::compositor
