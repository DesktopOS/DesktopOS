/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timer objects
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/intrusive/set.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/lock.h>
#include <kernel/object.h>
#include <string>

namespace desktop::kernel {
class Timer;
typedef boost::intrusive_ptr<Timer> TimerRef;

struct TimerMaxTag;
struct TimerMinTag;
typedef boost::intrusive::set_base_hook<boost::intrusive::tag<TimerMaxTag>> TimerMaxHook;
typedef boost::intrusive::set_base_hook<boost::intrusive::tag<TimerMinTag>> TimerMinHook;

class Timer : public Object, public TimerMaxHook, public TimerMinHook {
public:
  enum class Type { kAbsolute, kRelative };

  ~Timer();
  static TimerRef create(const std::string &path = "", CreateFlags flags = CreateFlags::kNone);

  uint64_t getMaxExpiration() const;
  uint64_t getMinExpiration() const;
  friend void processTimers(void *context);
  void set(Type type, uint64_t minExpiration, uint64_t maxExpiration = 0);

private:
  Timer(const std::string &path, InternalFlags flags);

  uint64_t creationTime_;
  uint64_t maxExpiration_;
  uint64_t minExpiration_;
  Type type_;
};

struct CompareTimersMax {
  inline constexpr bool operator()(const Timer &lhs, const Timer &rhs) const {
    return lhs.getMaxExpiration() < rhs.getMaxExpiration();
  }
};

struct CompareTimersMin {
  inline constexpr bool operator()(const Timer &lhs, const Timer &rhs) const {
    return lhs.getMinExpiration() < rhs.getMinExpiration();
  }
};

typedef boost::intrusive::multiset<Timer, boost::intrusive::base_hook<TimerMaxHook>,
                                   boost::intrusive::compare<CompareTimersMax>>
    MaxTimerQueue;

typedef boost::intrusive::multiset<Timer, boost::intrusive::base_hook<TimerMinHook>,
                                   boost::intrusive::compare<CompareTimersMin>>
    MinTimerQueue;

// The pending timers, ordered by each end of the window they may expire in. The queues are here
// rather than beside kernel/timer.cpp because the timer interrupt in arch/x86_64/time.cpp is what
// decides when to look at them.
extern MaxTimerQueue TimerQueueMax;
extern MinTimerQueue TimerQueueMin;
extern Spinlock TimerQueueLock;
} // namespace desktop::kernel
