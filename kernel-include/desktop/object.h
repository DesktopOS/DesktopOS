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
#include <desktop/syncbase.h>
#include <desktop/types.h>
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

class ExportType Object : private boost::noncopyable {
public:
  enum class AttributeFlags { kNone = 0, kCreateOnly = 1, kReplaceOnly = 2 };

  enum class CreateFlags {
    kNone = 0,
    kCreateOnly = 1,
    kOpenOnly = 2,
    kPersistent = 4,
    kDirectory = 8
  };

  Export virtual ~Object();
  Export void close();
  Export static ObjectRef create(const std::string &name = "",
                                 CreateFlags flags = CreateFlags::kNone);

  Export void Delete();
  Export virtual size_t getAttribute(const std::string &name, void *buffer, size_t length);
  Export virtual std::vector<std::string> getAttributeList();
  Export const std::string &getName() const;
  Export std::string getPath() const;
  Export virtual uint64_t getSize() const;
  // Named by boost::intrusive_ptr, which finds them by ADL. The spelling is an
  // interface with boost rather than a style choice, so it stays snake_case.
  Export friend void intrusive_ptr_add_ref(Object *p);
  Export friend void intrusive_ptr_release(Object *p);
  Export bool isDirectory() const;
  Export static ObjectRef open(const std::string &path);
  template <typename T> static boost::intrusive_ptr<T> open(const std::string &path) {
    auto object = boost::dynamic_pointer_cast<T>(open(path));
    if (object) {
      return object;
    } else {
      throw IncorrectTypeException();
    }
  }

  Export virtual uint64_t read(void *buffer, uint64_t length, uint64_t start = 0);
  Export void reference();
  Export virtual void setAttribute(const std::string &name, const void *buffer = nullptr,
                                   size_t length = 0, AttributeFlags flags = AttributeFlags::kNone);

  Export bool wait(int64_t timeout = -1);
  Export static int waitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);
  Export virtual uint64_t write(const void *buffer, uint64_t length, uint64_t start = 0);

  friend class Thread;

protected:
  enum class AttributeNamespace { kDevice, kSystem, kUser };

  enum InternalFlags {
    kNone = 0,
    kDeletionInProgress = 1,
    kDirectory = 2,
    kPersistent = 4,
    kWaitableNotify = 8,
    kWaitableSync = 0x10,
  };

  Export explicit Object(const std::string &path = "", InternalFlags flags = InternalFlags::kNone,
                         int signal = 0);

  Export std::vector<std::string> &getAttributeList(std::vector<std::string> &list);
  Export void initializationComplete();

  template <typename T = Object> boost::intrusive_ptr<T> makeShared() {
    return boost::intrusive_ptr<T>(static_cast<T *>(this));
  }

  Export std::pair<AttributeNamespace, std::string> parseAttributeName(const std::string &name);

  Export int signal(int count = 1, int maxCount = INT_MAX);
  Export void unsignal();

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
Flags(kernel::Object::AttributeFlags);
Flags(kernel::Object::CreateFlags);
Flags(kernel::Object::InternalFlags);
} // namespace desktop
