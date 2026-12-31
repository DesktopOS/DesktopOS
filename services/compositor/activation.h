/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows brought forward by their programs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace desktop::compositor {

// Which programs may bring a window forward, with Window.activate or by opening one, and so take
// the keyboard focus (see services/windows.md, Activation and Input). A program may do it once,
// within kLifetime of being allowed, which the Open service asks for as it opens a program a person
// is using asked for, or gives a running single instance an opening: a person asked for that
// application, so one of its windows coming forward is what they expect, where a program raising
// itself unasked is not.
//
// Pure policy, like TrustedInput: times are microseconds on the monotonic clock, passed in by the
// caller, and programs are their Loader sessions.
class Activations {
public:
  static constexpr uint64_t kLifetime = 10'000'000;

  // At most this many are held; allowing another forgets the oldest.
  static constexpr size_t kMaximum = 64;

  // `session` may activate one window until `now` + kLifetime, replacing what it was allowed
  // before. `tabOf` is the window whose stack one it opens goes in, or zero.
  void allow(uint64_t session, uint64_t now, uint32_t tabOf = 0) {
    std::erase_if(allowed_, [&](const Allowed &allowed) {
      return (allowed.session == session) || (allowed.until <= now);
    });
    if (allowed_.size() >= kMaximum) {
      allowed_.erase(allowed_.begin());
    }
    allowed_.push_back({session, now + kLifetime, tabOf});
  }

  // The window whose stack a window `session` opens at `now` goes in, or zero for none. Asked
  // before takesFocus, which uses what it was allowed.
  uint32_t tabOf(uint64_t session, uint64_t now) const {
    auto found = std::ranges::find_if(
        allowed_, [&](const Allowed &allowed) { return allowed.session == session; });
    return (found != allowed_.end() && now < found->until) ? found->tabOf : 0;
  }

  // Whether `session` may activate a window at `now`, which uses what it was allowed.
  bool take(uint64_t session, uint64_t now) {
    auto found = std::ranges::find_if(
        allowed_, [&](const Allowed &allowed) { return allowed.session == session; });
    if (found == allowed_.end()) {
      return false;
    }
    auto fresh = now < found->until;
    allowed_.erase(found);
    return fresh;
  }

  // The program a new window opens for: its session, the sessions that launched it, nearest first
  // (Provider.connect's `launchers`), and whether it holds `windows:desktop`.
  struct Opener {
    uint64_t session = 0;
    std::span<const uint64_t> launchers;
    bool desktop = false;
  };

  // Whether a new window of `opener`'s takes the keyboard focus as it opens, while the program
  // `focused` has it (zero for none): one of the desktop's does; so does one of the program with
  // the focus, or of a program it launched, directly or through others; and so does the first of a
  // program allowed to come forward, which uses what it was allowed. See services/windows.md,
  // Input.
  bool takesFocus(const Opener &opener, uint64_t focused, uint64_t now) {
    if (opener.desktop) {
      return true;
    }
    if (focused && ((focused == opener.session) ||
                    std::ranges::find(opener.launchers, focused) != opener.launchers.end())) {
      return true;
    }
    return take(opener.session, now);
  }

  // The focus left the program `session` at `now`. For kLifetime it still counts as the program a
  // person is using, as a launcher that closed as it asked for a program to be opened is.
  void left(uint64_t session, uint64_t now) {
    if (!session) {
      return;
    }
    std::erase_if(left_, [&](const Left &held) {
      return (held.session == session) || (held.at + kLifetime <= now);
    });
    if (left_.size() >= kMaximum) {
      left_.erase(left_.begin());
    }
    left_.push_back({session, now});
  }

  // Whether a person is using `session` at `now`: it is `focused`, the program with the focus, or
  // had the focus within kLifetime.
  bool inUse(uint64_t session, uint64_t focused, uint64_t now) const {
    if (!session) {
      return false;
    }
    return (session == focused) || std::ranges::any_of(left_, [&](const Left &held) {
             return (held.session == session) && (now < held.at + kLifetime);
           });
  }

  // `window` of `session` opened at `now` without the focus. Allowing its program to come forward
  // within kLifetime brings it forward then (waitingFor), as when the program opens its window
  // before the Open service has allowed it.
  void waiting(uint64_t session, uint32_t window, uint64_t now) {
    std::erase_if(waiting_, [&](const Waiting &held) {
      return (held.session == session) || (held.at + kLifetime <= now);
    });
    if (waiting_.size() >= kMaximum) {
      waiting_.erase(waiting_.begin());
    }
    waiting_.push_back({session, window, now});
  }

  // The window of `session` waiting from within kLifetime of `now`, forgetting it, or zero.
  uint32_t waitingFor(uint64_t session, uint64_t now) {
    auto found = std::ranges::find_if(waiting_,
                                      [&](const Waiting &held) { return held.session == session; });
    if (found == waiting_.end()) {
      return 0;
    }
    auto window = (now < found->at + kLifetime) ? found->window : 0;
    waiting_.erase(found);
    return window;
  }

  // Forgets a window that closed or took the focus, so nothing brings it forward later.
  void settled(uint32_t window) {
    std::erase_if(waiting_, [&](const Waiting &held) { return held.window == window; });
  }

private:
  struct Allowed {
    uint64_t session;
    uint64_t until;
    uint32_t tabOf;
  };
  struct Left {
    uint64_t session;
    uint64_t at;
  };
  struct Waiting {
    uint64_t session;
    uint32_t window;
    uint64_t at;
  };

  // In the order they were allowed, left and opened.
  std::vector<Allowed> allowed_;
  std::vector<Left> left_;
  std::vector<Waiting> waiting_;
};
} // namespace desktop::compositor
