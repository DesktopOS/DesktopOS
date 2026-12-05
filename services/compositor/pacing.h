/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   When a GPU pass starts
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace desktop::compositor {

// When a GPU pass starts, so that everything damaged during a refresh is drawn by one pass shortly
// before the screen next latches an image. A pass started as soon as anything was damaged would
// queue a present for each commit, and a commit behind two queued presents is answered two or three
// refreshes later. See services/windows.md, Backends.
//
// A pass starts a margin before the refresh it aims for. The margin is predicted from what recent
// passes cost, plus a guard for what those costs do not include. Starting a pass too late costs a
// whole refresh where starting it too early costs only the difference, so the margin rises at once
// and falls slowly. A pass that misses its refresh raises it further and holds it there.
//
// Refreshes are predicted from when presents reached the screen, a period apart: the output's
// refresh rate's, or 60 Hz's where it reports none. An output with variable refresh shows each
// present as it comes, so there is no refresh to aim for and a pass starts at once. Times are
// microseconds on the monotonic clock. Arithmetic only, so it is tested on the build machine.
class Pacing {
public:
  // The period where the output reports no refresh rate. The HP's panel measured 60.1 Hz by its
  // flips; a period slightly long drifts later only within kTrusted.
  static constexpr uint64_t kPeriod = 16'667;

  // How long after a present was shown its time still predicts refreshes. Past it, a pass starts
  // at once, and its own present gives the next prediction.
  static constexpr uint64_t kTrusted = 250'000;

  // How much later than the refresh a present's report is taken to be its thread's latency. A
  // report is the refresh plus however long the waiting thread took to run, so a later one says
  // nothing about the refresh.
  static constexpr uint64_t kLatency = 1'500;

  // The margin before any pass has been measured.
  static constexpr uint64_t kInitialMargin = 6'000;

  // Added to the costliest recent pass, for what its cost does not include: the timer starting the
  // pass late, the present thread waking for the GPU's fence, and the flip's own write.
  static constexpr uint64_t kGuard = 1'500;

  static constexpr uint64_t kMinimumMargin = 2'500;
  // The largest margin is a millisecond short of the period.
  static constexpr uint64_t kMaximumMarginShort = 1'000;

  // How many passes the prediction looks back over: half a second at 60 Hz, so a whole-screen pass
  // keeps the margin up through what usually follows one.
  static constexpr size_t kWindow = 32;

  // The hysteresis on the way down: the margin falls only once the prediction has been this far
  // below it for kSettle passes running, and then by kStep.
  static constexpr uint64_t kBand = 500;
  static constexpr uint32_t kSettle = 30;
  static constexpr uint64_t kStep = 500;

  // What a missed refresh adds to the margin, and how many passes after it the margin cannot fall.
  static constexpr uint64_t kMissPenalty = 2'000;
  static constexpr uint32_t kMissHold = 300;

  // When a pass starts and the refresh it aims for, which is zero with nothing to predict from.
  struct Plan {
    uint64_t start = 0;
    uint64_t refresh = 0;
  };

  // The output's refresh rate in thousandths of a hertz, zero for none, and whether it is variable.
  void setRefresh(uint32_t refreshMillihertz, bool variable) {
    period_ = refreshMillihertz ? std::max<uint64_t>(1'000'000'000ull / refreshMillihertz, 2'000)
                                : kPeriod;
    variable_ = variable;
    margin_ = std::clamp(margin_, kMinimumMargin, maximumMargin());
  }

  uint64_t period() const { return period_; }

  // When the latest present was shown: the refresh predicted from the one before where its report
  // came within kLatency after it, and otherwise the report's time. Zero before any and after
  // clear. It may be older than kTrusted.
  uint64_t refresh() const { return refresh_; }

  uint64_t maximumMargin() const { return std::max(period_ - kMaximumMarginShort, kMinimumMargin); }

  // A present reached the screen, as reported at `at`.
  void shown(uint64_t at) {
    if (refresh_ && (at >= refresh_) && (at - refresh_ <= kTrusted)) {
      auto predicted = refresh_ + (at - refresh_ + period_ / 2) / period_ * period_;
      if ((at >= predicted) && (at - predicted <= kLatency)) {
        refresh_ = predicted;
        return;
      }
    }
    refresh_ = at;
  }

  // Forgets when anything was shown, as when presenting ends. What passes cost is kept, since they
  // are as likely to cost the same when presenting starts again.
  void clear() { refresh_ = 0; }

  // A pass cost `cost` from its start until it was submitted and drawn.
  void drew(uint64_t cost) {
    measured_ = true;
    costs_[next_++ % kWindow] = cost;
    uint64_t peak = 0;
    for (auto recent : costs_) {
      peak = std::max(peak, recent);
    }
    auto wanted = std::clamp(peak + kGuard, kMinimumMargin, maximumMargin());

    if (wanted > margin_) {
      margin_ = wanted;
      quiet_ = 0;
      return;
    }
    if (wanted + kBand > margin_) {
      quiet_ = 0;
      return;
    }
    if (hold_) {
      --hold_;
      return;
    }
    if (++quiet_ >= kSettle) {
      quiet_ = 0;
      margin_ = std::max(wanted, margin_ - kStep);
    }
  }

  // Whether a pass aimed at `refresh` missed it, going by when its present was reported at `at`,
  // and raises the margin if it did. One aimed at nothing cannot miss.
  bool landed(uint64_t refresh, uint64_t at) {
    if (!refresh || (at <= refresh + period_ / 2)) {
      return false;
    }
    margin_ = std::min(margin_ + kMissPenalty, maximumMargin());
    hold_ = kMissHold;
    quiet_ = 0;
    return true;
  }

  // When a pass for damage that arrived at `now` should start: the margin before the first
  // predicted refresh it can still make, or `now` with nothing to predict from or variable refresh.
  Plan plan(uint64_t now) const {
    if (variable_ || !refresh_ || (now < refresh_) || (now - refresh_ > kTrusted)) {
      return {now, 0};
    }
    auto refresh = refresh_ + (now - refresh_ + margin_ + period_ - 1) / period_ * period_;
    return {refresh - margin_, refresh};
  }

  // The latest a commit made at `now` can arrive and be drawn for the next refresh, or zero with
  // nothing to predict from.
  uint64_t deadline(uint64_t now) const {
    auto next = plan(now);
    return next.refresh ? next.start : 0;
  }

  // When a commit that is not to be shown before `target` should enter the scene, as it is at
  // `now`, so that it is shown at the first refresh at or after the target, or with `nearest`, at
  // the refresh nearest it. The pass aiming at the refresh before that one starts a margin before
  // it, and the pass aiming at the one wanted a margin before that, a period later; the commit
  // enters halfway between, clear of both. With nothing predicting refreshes the commit enters at
  // the target, and its pass is shown at the refresh after it, or with `nearest` half a period
  // before it. With variable refresh a pass starts at once and is shown as it is drawn, so the
  // commit enters what recent passes cost before the target. Never before `now`.
  uint64_t release(uint64_t target, bool nearest, uint64_t now) const {
    auto at = target;
    if (variable_) {
      at = target - std::min(target, cost());
    } else if (refresh_ && (now >= refresh_) && (now - refresh_ <= kTrusted)) {
      auto aim = nearest ? target - std::min(target, period_ / 2) : target;
      if (aim <= refresh_) {
        return now;
      }
      auto refresh = refresh_ + (aim - refresh_ + period_ - 1) / period_ * period_;
      at = refresh - std::min(refresh, margin_ + period_ / 2);
    } else if (nearest) {
      at = target - std::min(target, period_ / 2);
    }
    return std::max(at, now);
  }

  // What recent passes cost at most from their start until they were drawn, or zero before any.
  uint64_t cost() const { return (measured_ && margin_ > kGuard) ? margin_ - kGuard : 0; }

  uint64_t margin() const { return margin_; }

private:
  uint64_t period_ = kPeriod;
  bool variable_ = false;
  uint64_t refresh_ = 0;
  uint64_t margin_ = kInitialMargin;
  bool measured_ = false;
  std::array<uint64_t, kWindow> costs_{};
  size_t next_ = 0;
  uint32_t quiet_ = 0;
  uint32_t hold_ = 0;
};
} // namespace desktop::compositor
