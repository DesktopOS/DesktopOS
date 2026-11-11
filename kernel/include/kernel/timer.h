/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Timer objects
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/timer.h>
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

  // Rights a handle to a timer can carry.
  using Rights = TimerRights;

  ObjectType type() const override { return ObjectType::kTimer; }

  // Arms the timer, replacing any previous setting. It fires once `expiration` has passed, and at
  // most `slack` microseconds after, which lets several timers expire in one interrupt. Zero asks
  // for none; kDefaultSlack, or leaving it out, asks for the calling thread's default
  // (defaultSlack).
  //
  // Leaves the timer unsignalled, so a binding or wait made before this hears about this expiry,
  // not the previous one.
  void set(Type type, uint64_t expiration, uint64_t slack = kDefaultSlack);

  // Disarms the timer and returns whether it was armed. Does not unsignal: a timer that fired has
  // fired, and a caller wanting it unsignalled sets it again.
  //
  // An expiry processTimers has already taken off the queues but not yet signalled counts as armed,
  // and is withdrawn: once this returns, the timer is not signalled for any earlier setting. Every
  // wait cancels its thread's timer as it ends, and then sets the same timer for the next one, so
  // an expiry that outlived its wait would otherwise end the next wait before its deadline.
  //
  // The caller must hold a reference, since this drops the queues'.
  bool cancel();

private:
  Timer();

  // processTimers' two steps, split by releasing the queue lock, which is above the level
  // signalling runs at. takeExpired removes the timer from the queues and returns the setting it
  // expires; the queue lock must be held, and the queues' reference passes to the caller. expire
  // then signals, unless the timer was set or cancelled in between.
  uint64_t takeExpired();
  void expire(uint64_t generation);

  uint64_t creationTime_;
  uint64_t maxExpiration_;
  uint64_t minExpiration_;
  Type type_;

  // Counts settings and cancellations, so an expiry can tell whether it still belongs to the
  // current setting. Changed under both the object lock and TimerQueueLock, so either is enough to
  // read it.
  uint64_t generation_ = 0;

  // Taken off the queues by processTimers and not yet signalled. Under TimerQueueLock.
  bool expiring_ = false;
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

// How late a timer the calling thread arms for `interval` microseconds from now may fire when it
// names no slack: a share of the interval, capped, both set by the thread's latency class and
// level. See kernel/time.md#slack.
uint64_t defaultSlack(uint64_t interval);

// A look at the timer queue: expires every timer whose window has opened and makes sure some
// processor will look again by the time the rest must fire. Each processor's timerQueueDpc.
void processTimers(void *context);

// The timer queue's part of the timer interrupt, on whichever processor took it, at timer level:
// queues this processor's look at the queue if it promised one by now, or if a timer has come due
// while it was awake anyway. See kernel/time.md#the-timer-queue.
void timerQueueInterrupt(uint64_t now);

// The timer queue's part of a processor going idle, called by the idle loop before it chooses how
// to wait: expires whatever has come due, since this processor is awake now, and withdraws a
// promise to look at the queue that nothing in it needs any more.
void timerQueueIdle();

#ifdef DBG
// Gives up this processor's promise to look at the timer queue and has processor `to` look
// instead, for debugHang, which stops this processor from taking interrupts. Test builds only.
void leaveTimerQueue(unsigned to);
#endif
} // namespace desktop::kernel
