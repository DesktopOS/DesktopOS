/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/lock.h>
#include <memory>
#include <set>

namespace desktop::kernel {
class Object;
class Thread;
struct WaitBlock;

typedef boost::intrusive_ptr<Object> ObjectRef;
typedef std::shared_ptr<WaitBlock> WaitBlockRef;

// What a thread waiting on an object is registered in its waiter set as. One per object per wait,
// so a thread inside waitMultiple holds several and the first to be signalled wakes it.
struct WaitBlock {
  WaitBlock(ObjectRef object, Thread *thread, int number);

  ObjectRef object;
  Thread *thread;
  int number;
  bool signalled;
};

class Object : private boost::noncopyable {
public:
  virtual ~Object() = default;
  void close();

  // Named by boost::intrusive_ptr, which finds them by ADL. The spelling is an
  // interface with boost rather than a style choice, so it stays snake_case.
  friend void intrusive_ptr_add_ref(Object *p);
  friend void intrusive_ptr_release(Object *p);

  void reference();
  bool wait(int64_t timeout = -1);
  static int waitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);

  friend class Thread;

protected:
  enum InternalFlags {
    kNone = 0,
    kWaitableNotify = 1,
    kWaitableSync = 2,
  };

  explicit Object(InternalFlags flags = InternalFlags::kNone, int signal = 0);

  template <typename T = Object> boost::intrusive_ptr<T> makeShared() {
    return boost::intrusive_ptr<T>(static_cast<T *>(this));
  }

  int signal(int count = 1, int maxCount = INT_MAX);
  void unsignal();

  Spinlock lock_;

private:
  // What signal() does once it holds the lock, for a caller that is already inside its own critical
  // section on this object. The lock is not recursive, so reaching signal() from in there spins on
  // a lock this processor is holding and never comes back.
  //
  // The object lock must already be held.
  int signalLocked(int count = 1, int maxCount = INT_MAX);

  // The object lock must already be held.
  void wake(int count);

  std::atomic<std::underlying_type<InternalFlags>::type> flags_;
  std::atomic<int> refCount_;
  int signal_;
  std::set<WaitBlockRef> waiters_;
};
} // namespace desktop::kernel

namespace desktop {
Flags(kernel::Object::InternalFlags);
} // namespace desktop
