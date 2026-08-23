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
#include <kernel/object.h>
#include <kernel/spinlock.h>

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
  static TimerRef create();

  uint64_t getMaxExpiration() const;
  uint64_t getMinExpiration() const;
  friend void processTimers(void *context);

  // What a handle to one of these permits.
  using Rights = TimerRights;

  ObjectType type() const override { return ObjectType::kTimer; }

  // Arms the timer, replacing whatever it was set to. The window is what lets several timers expire
  // in one interrupt: the timer may fire any time between the two, and a max of zero asks for it at
  // the minimum exactly.
  //
  // This leaves the timer unsignalled, so a binding or a wait made before it is one that will hear
  // about this expiry rather than the last one.
  void set(Type type, uint64_t minExpiration, uint64_t maxExpiration = 0);

  // Disarms the timer, and says whether it was armed. It does not unsignal: a timer that has
  // already fired has fired, and a caller wanting it unsignalled sets it again.
  //
  // Membership of the queues is the whole of the question, and it is asked under the queue lock,
  // because processTimers takes a timer out of them and then signals and closes it outside -- so
  // one this does not find is already on its way out through there, and the reference the queues
  // held belongs to that path.
  //
  // The caller must hold a reference, since this drops the one the queues held.
  bool cancel();

private:
  Timer();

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
