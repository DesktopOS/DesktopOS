/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processors that share a frequency
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <kernel/performance.h>

// The governor of processors that can only run at the same frequency, as each cluster of an Apple
// chip's does. It is the fastest any of them calls for. Touches no hardware, so it is tested on the
// build machine (kernel/kernel/governor_test.cpp). See kernel/performance.md#clusters.
namespace desktop::kernel {
class SpeedCluster {
public:
  static constexpr unsigned kMaxMembers = 16;

  // How long every processor is idle before the cluster goes to its slowest state.
  static constexpr uint64_t kRestPeriod = 100000;

  // The states, fastest first, with `sustained` the slowest an interactive thread is given and
  // `applied` the one in force.
  void setStates(const PerformanceState *states, unsigned count, unsigned sustained,
                 unsigned applied) {
    count_ = std::min<unsigned>(count, kMaxPerformanceStates);
    std::copy_n(states, count_, states_.begin());
    sustained_ = sustained;
    applied_ = applied;
  }

  unsigned count() const { return count_; }
  unsigned applied() const { return applied_; }
  const PerformanceState &state(unsigned index) const { return states_[index]; }

  // Adds a processor, which starts out wanting the state in force. False if there is no room.
  bool add(ProcessorPerformance &member, bool busy, uint64_t now) {
    if (memberCount_ == kMaxMembers) {
      return false;
    }
    members_[memberCount_++] = &member;
    member.current = applied_;
    member.reported.store(applied_, std::memory_order_relaxed);
    member.window.restart(now);
    member.window.busySince = busy ? now : 0;
    member.idleSince = now;
    return true;
  }

  // The processor runs a thread, from its idle thread or from another of a different class.
  void run(ProcessorPerformance &member, bool interactive, uint64_t now) {
    if (!member.window.busySince) {
      member.window.begin(now);
    }
    member.interactive = interactive;
  }

  // The processor goes idle. Returns whether that ended a window.
  bool idle(ProcessorPerformance &member, uint64_t now) {
    charge(member, now);
    member.window.busySince = 0;
    member.interactive = false;
    member.idleSince = now;
    if (!member.window.worthJudging(now)) {
      return false;
    }
    member.current = member.window.judge(states_.data(), count_, 0, now);
    return true;
  }

  // The processor has been busy for a while. Returns whether that ended a window.
  bool look(ProcessorPerformance &member, uint64_t now) {
    if (now - member.window.start < governor::kSamplePeriod) {
      return false;
    }
    charge(member, now);
    member.current = member.window.judge(states_.data(), count_, 0, now);
    return true;
  }

  // The state to go to. A faster one than is in force as soon as a processor wants it, and a slower
  // one only once a window has been judged, so that threads that take turns do not have the
  // frequency follow each of them. While every processor is idle it stays as it is for a while, for
  // work that comes back, and then goes to the slowest, which takes the least power to keep.
  //
  // What an idle processor's last window called for counts for one more period, since work that
  // comes at a steady rate will be back by then.
  unsigned next(bool judged, bool fastest, uint64_t now) const {
    auto wanted = count_ - 1;
    auto busy = false;
    for (unsigned index = 0; index < memberCount_; ++index) {
      const auto &member = *members_[index];
      if (member.window.busySince) {
        busy = true;
        wanted = std::min({wanted, member.current, member.interactive ? sustained_ : wanted});
      } else if (now < member.idleSince + governor::kSamplePeriod) {
        wanted = std::min(wanted, member.current);
      }
    }
    if (fastest) {
      return 0;
    }
    if (auto since = restingSince(); since && (now >= since + kRestPeriod)) {
      return count_ - 1;
    }
    return ((busy && judged) || (wanted < applied_)) ? wanted : applied_;
  }

  // Since when every processor has been idle, or zero if one is not or the slowest state is in
  // force.
  uint64_t restingSince() const {
    uint64_t since = 0;
    for (unsigned index = 0; index < memberCount_; ++index) {
      const auto &member = *members_[index];
      if (member.window.busySince) {
        return 0;
      }
      since = std::max(since, member.idleSince);
    }
    return (applied_ + 1 < count_) ? since : 0;
  }

  // The hardware has been asked for `state`. What each processor has done until now it did at the
  // frequency there was.
  void apply(unsigned state, uint64_t now) {
    for (unsigned index = 0; index < memberCount_; ++index) {
      charge(*members_[index], now);
      members_[index]->reported.store(state, std::memory_order_relaxed);
    }
    applied_ = state;
  }

private:
  void charge(ProcessorPerformance &member, uint64_t now) {
    member.busyIn[applied_].fetch_add(member.window.charge(now, states_[applied_].frequency),
                                      std::memory_order_relaxed);
  }

  std::array<PerformanceState, kMaxPerformanceStates> states_{};
  unsigned count_ = 0;
  unsigned sustained_ = 0;
  unsigned applied_ = 0;
  std::array<ProcessorPerformance *, kMaxMembers> members_{};
  unsigned memberCount_ = 0;
};
} // namespace desktop::kernel
