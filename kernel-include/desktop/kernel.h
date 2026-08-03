/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/intrusive/set.hpp>
#include <cstdint>
#include <desktop/kernelbase.h>
#include <desktop/object.h>
#include <desktop/types.h>
#include <string>

namespace desktop::kernel {
class Timer;
typedef boost::intrusive_ptr<Timer> TimerRef;

class ExportType Dpc : public boost::intrusive::slist_base_hook<>, private boost::noncopyable {
public:
  typedef void (*DpcFunction)(void *context);
  Export Dpc(DpcFunction function, void *context = nullptr);
  Export bool queue(int number = -1);

private:
  static void handler(TrapFrame *frame);

  void *context_;
  DpcFunction function_;
  Spinlock lock_;
};

struct TimerMaxTag;
struct TimerMinTag;
typedef boost::intrusive::set_base_hook<boost::intrusive::tag<TimerMaxTag>> TimerMaxHook;
typedef boost::intrusive::set_base_hook<boost::intrusive::tag<TimerMinTag>> TimerMinHook;

class ExportType Timer : public Object, public TimerMaxHook, public TimerMinHook {
public:
  enum class Type { kAbsolute, kRelative };

  ~Timer();
  Export static TimerRef create(const std::string &path = "",
                                CreateFlags flags = CreateFlags::kNone);

  Export uint64_t getMaxExpiration() const;
  Export uint64_t getMinExpiration() const;
  friend void processTimers(void *context);
  void set(Type type, uint64_t minExpiration, uint64_t maxExpiration = 0);

private:
  Timer(const std::string &path, InternalFlags flags);

  uint64_t creationTime_;
  uint64_t maxExpiration_;
  uint64_t minExpiration_;
  Type type_;
};
} // namespace desktop::kernel
