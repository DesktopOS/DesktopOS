/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/lock.h>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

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
  enum class CreateFlags {
    kNone = 0,
    kCreateOnly = 1,
    kOpenOnly = 2,
    kPersistent = 4,
    kDirectory = 8
  };

  virtual ~Object();
  void close();
  static ObjectRef create(const std::string &name = "", CreateFlags flags = CreateFlags::kNone);

  void Delete();
  const std::string &getName() const;
  std::string getPath() const;
  virtual uint64_t getSize() const;
  // Named by boost::intrusive_ptr, which finds them by ADL. The spelling is an
  // interface with boost rather than a style choice, so it stays snake_case.
  friend void intrusive_ptr_add_ref(Object *p);
  friend void intrusive_ptr_release(Object *p);
  bool isDirectory() const;
  static ObjectRef open(const std::string &path);
  template <typename T> static boost::intrusive_ptr<T> open(const std::string &path) {
    auto object = boost::dynamic_pointer_cast<T>(open(path));
    if (object) {
      return object;
    } else {
      throw IncorrectTypeException();
    }
  }

  virtual uint64_t read(void *buffer, uint64_t length, uint64_t start = 0);
  void reference();
  bool wait(int64_t timeout = -1);
  static int waitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);
  virtual uint64_t write(const void *buffer, uint64_t length, uint64_t start = 0);

  friend class Thread;

protected:
  enum InternalFlags {
    kNone = 0,
    kDeletionInProgress = 1,
    kDirectory = 2,
    kPersistent = 4,
    kWaitableNotify = 8,
    kWaitableSync = 0x10,
  };

  explicit Object(const std::string &path = "", InternalFlags flags = InternalFlags::kNone,
                  int signal = 0);

  void initializationComplete();

  template <typename T = Object> boost::intrusive_ptr<T> makeShared() {
    return boost::intrusive_ptr<T>(static_cast<T *>(this));
  }

  int signal(int count = 1, int maxCount = INT_MAX);
  void unsignal();

  Spinlock lock_;

private:
  void addChild(Object *object);
  static ObjectRef internalOpen(const std::string &path);
  void removeChild(Object *object);

  // What signal() does once it holds the lock, for a caller that is already inside its own critical
  // section on this object. The lock is not recursive, so reaching signal() from in there spins on
  // a lock this processor is holding and never comes back.
  //
  // The object lock must already be held.
  int signalLocked(int count = 1, int maxCount = INT_MAX);

  // The object lock must already be held.
  void wake(int count);

  std::map<std::string, Object *> children_;
  std::atomic<std::underlying_type<InternalFlags>::type> flags_;
  std::string name_;
  ObjectRef parent_;
  std::atomic<int> refCount_;
  int signal_;
  std::set<WaitBlockRef> waiters_;
};
} // namespace desktop::kernel

namespace desktop {
Flags(kernel::Object::CreateFlags);
Flags(kernel::Object::InternalFlags);
} // namespace desktop
