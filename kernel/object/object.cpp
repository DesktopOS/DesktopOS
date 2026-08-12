/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/object.h>

namespace desktop::kernel {

ObjectRef Root;

Object::Object(const std::string &path, InternalFlags flags, int signal)
    : flags_(flags), refCount_(0), signal_(signal) {
  if (isSet(flags, InternalFlags::kWaitableNotify | InternalFlags::kWaitableSync) || (signal < 0)) {
    throw InvalidParameterException();
  }

  // Prevent the object from being opened until construction is complete.
  flags_ |= InternalFlags::kDeletionInProgress;

  if (!path.empty()) {
    if (path[0] != '/') {
      throw InvalidParameterException();
    }

    name_ = path.substr(path.find_last_of('/') + 1);
    parent_ = internalOpen(path.substr(0, path.find_last_of('/')));
    parent_->addChild(this);
  }
}

// Unlinking here rather than in close() is what covers an object whose derived constructor threw.
// The base registers a child with its parent before the derived class runs, and close() never runs
// for an object that was never finished, so a parent would be left holding a pointer to freed
// memory. Erasing by name costs nothing when there is nothing to erase.
Object::~Object() {
  if (!name_.empty()) {
    parent_->removeChild(this);
  }
}

void Object::addChild(Object *object) {
  if (!isDirectory()) {
    throw NotADirectoryException();
  }

  Lock::Region lock(lock_);

  if (children_.count(object->name_)) {
    throw AlreadyExistsException();
  }

  children_[object->name_] = object;
}

void Object::close() {
  int newRefCount = --refCount_;
  if (!newRefCount &&
      ((flags_ & InternalFlags::kDeletionInProgress) || !(flags_ & InternalFlags::kPersistent))) {
    // Marked before the destructor runs, so that a path lookup arriving in the middle of one finds
    // an object that is going away rather than raising its reference count back off zero. The
    // window between the decrement above and this is still open; closing it belongs to close()
    // itself rather than here.
    flags_ |= InternalFlags::kDeletionInProgress;

    // The destructor takes the object out of its parent.
    delete this;
  } else if (newRefCount < 0) {
    panic("Object closed when there are no outstanding references");
  }
}

ObjectRef Object::create(const std::string &path, CreateFlags flags) {
  if (isSet(flags, CreateFlags::kCreateOnly | CreateFlags::kOpenOnly)) {
    throw InvalidParameterException();
  }

  InternalFlags internal = InternalFlags::kNone;
  if (isSet(flags, CreateFlags::kDirectory)) {
    internal |= InternalFlags::kDirectory;
  }
  if (isSet(flags, CreateFlags::kPersistent)) {
    internal |= InternalFlags::kPersistent;
  }

  if (path.empty()) {
    if (isSet(flags, CreateFlags::kOpenOnly)) {
      throw InvalidParameterException();
    }

    goto Construct;
  }

  if (isSet(flags, CreateFlags::kCreateOnly)) {
    goto Construct;
  } else if (isSet(flags, CreateFlags::kOpenOnly)) {
    return open(path);
  } else {
    try {
      return open(path);
    } catch (NotFoundException) {
      goto Construct;
    }
  }

Construct:
  auto object = new Object(path, internal);
  object->initializationComplete();
  return object->makeShared();
}

void Object::Delete() { flags_ |= InternalFlags::kDeletionInProgress; }

size_t Object::getAttribute(const std::string &name, void *buffer, size_t length) {
  throw NotFoundException();
}

std::vector<std::string> Object::getAttributeList() {
  std::vector<std::string> list;
  return getAttributeList(list);
}

std::vector<std::string> &Object::getAttributeList(std::vector<std::string> &list) { return list; }

const std::string &Object::getName() const { return name_; }

std::string Object::getPath() const {
  std::string path = "/" + name_;

  for (auto parent = parent_; parent && parent->parent_; parent = parent->parent_) {
    path = "/" + parent->name_ + path;
  }

  return path;
}

uint64_t Object::getSize() const { return 0; }

void Object::initializationComplete() { flags_ ^= InternalFlags::kDeletionInProgress; }

ObjectRef Object::internalOpen(const std::string &path) {
  if (path.empty()) {
    return Root;
  }

  Object *object = Root.get();
  size_t position = 1;
  for (;;) {
    size_t nextPosition = path.find('/', position);
    if (nextPosition == std::string::npos) {
      break;
    } else if ((nextPosition - position) == 0) {
      throw InvalidParameterException();
    }

    std::string component = path.substr(position, nextPosition - position);

    Lock::Region lock(object->lock_, Lock::Access::kShared);
    if (!object->children_.count(component)) {
      throw NotFoundException();
    }

    object = object->children_[component];
    position = nextPosition + 1;
  }

  std::string name = path.substr(position);
  if (name.empty()) {
    throw InvalidParameterException();
  }

  Lock::Region lock(object->lock_, Lock::Access::kShared);
  if (!object->children_.count(name)) {
    throw NotFoundException();
  }

  // If the object is being deleted (or constructed), act as if it does not exist.
  object = object->children_[name];
  if (object->flags_ & InternalFlags::kDeletionInProgress) {
    throw NotFoundException();
  }

  return object->makeShared();
}

void intrusive_ptr_add_ref(Object *object) { object->reference(); }

void intrusive_ptr_release(Object *object) { object->close(); }

bool Object::isDirectory() const { return (flags_ & InternalFlags::kDirectory); }

ObjectRef Object::open(const std::string &path) {
  if (path[0] != '/') {
    throw InvalidParameterException();
  }

  return internalOpen(path);
}

std::pair<Object::AttributeNamespace, std::string>
Object::parseAttributeName(const std::string &name) {
  std::pair<AttributeNamespace, std::string> ret;

  if (name.substr(0, 7) == "Device.") {
    ret.first = AttributeNamespace::kDevice;
  } else if (name.substr(0, 7) == "System.") {
    ret.first = AttributeNamespace::kSystem;
  } else if (name.substr(0, 5) == "User.") {
    ret.first = AttributeNamespace::kUser;
  } else {
    throw InvalidParameterException();
  }

  auto separator = name.find_first_of('.');
  if ((separator == std::string::npos) || (separator != name.find_last_of('.'))) {
    throw InvalidParameterException();
  }

  ret.second = name.substr(separator + 1);
  if (ret.second.empty()) {
    throw InvalidParameterException();
  }

  return ret;
}

uint64_t Object::read(void *buffer, uint64_t length, uint64_t start) {
  throw NotImplementedException();
}

void Object::reference() { ++refCount_; }

void Object::removeChild(Object *object) {
  Lock::Region lock(lock_);
  children_.erase(object->name_);
}

void Object::setAttribute(const std::string &name, const void *buffer, size_t length,
                          AttributeFlags flags) {
  throw NotImplementedException();
}

int Object::signal(int count, int maxCount) {
  if ((flags_ & (InternalFlags::kWaitableNotify | InternalFlags::kWaitableSync)) == 0) {
    throw InvalidOperationException();
  }

  Lock::Region lock(lock_);
  return signalLocked(count, maxCount);
}

// Object lock must already be held when calling this function!
int Object::signalLocked(int count, int maxCount) {
  int oldCount = signal_;

  // WaitableNotify objects wake all waiters (and further attempts to wait succeed without
  // blocking). A signal of 1 represents a signalled object, and 0 represents non-signalled.
  if (flags_ & InternalFlags::kWaitableNotify) {
    if (count != 1) {
      throw InvalidParameterException();
    }

    signal_ = 1;
    wake(INT_MAX);
  } else {
    // WaitableSync objects wake up to as many waiters as specified by count. The signal is
    // incremented by count as well. The sum is taken in sixty-four bits, so a count large enough
    // to overflow it is refused by the comparison rather than wrapping past it.
    int64_t updated = static_cast<int64_t>(signal_) + count;
    if ((count < 1) || (updated > maxCount)) {
      throw InvalidParameterException();
    }

    // A signal count below zero is the number of blocked waiters, since only a wait that took it
    // below zero blocked. Those are the ones there is now something for, and any count past them
    // raises the signal instead of waking anybody.
    int woken = static_cast<int>(std::min<int64_t>(count, std::max(-signal_, 0)));

    signal_ = static_cast<int>(updated);
    wake(woken);
  }

  return oldCount;
}

void Object::unsignal() {
  if ((flags_ & InternalFlags::kWaitableNotify) == 0) {
    throw InvalidOperationException();
  }

  Lock::Region lock(lock_);
  signal_ = 0;
}

bool Object::wait(int64_t timeout) {
  ObjectRef objects[1];
  objects[0] = makeShared();

  if (waitMultiple(1, objects, timeout) == 0) {
    // The specified object was signalled.
    return true;
  }

  // The timeout was reached.
  return false;
}

int Object::waitMultiple(int number, ObjectRef objects[], int64_t timeout) {
  for (int i = 0; i < number; ++i) {
    if ((objects[i]->flags_ & (InternalFlags::kWaitableNotify | InternalFlags::kWaitableSync)) ==
        0) {
      throw InvalidOperationException();
    }
  }

  auto thread = currentThread();
  assert(thread->state_ == Thread::State::kRunning);

  // Place the thread into the first wait state: WaitProcessing. In this state, the wait can be
  // aborted by finding a signalled object. It can also be aborted if an object for which a wait
  // block has already been constructed is signalled. A thread in WaitProcessing may be preempted
  // and placed on the ready queue, but its state will not change to Ready.
  thread->state_ = Thread::State::kWaitProcessing;

  int earlyAbort = -1;
  for (int i = 0; i < number; ++i) {
    // If the wait has been aborted (due to an object that the thread is attempting to wait on
    // being signalled), do not process further objects. There is no particular synchronization
    // requirement here -- aborting early is an optimization.
    if (thread->state_ == Thread::State::kWaitAborted) {
      break;
    }

    // All operations on object signal and waiter lists requires the object lock to be held.
    // The thread does not require a lock, as the thread itself (while running) is the only
    // actor to modify its awaiting list.
    Lock::Region lock(objects[i]->lock_);

    if (((objects[i]->flags_ & InternalFlags::kWaitableNotify) && (objects[i]->signal_)) ||
        ((objects[i]->flags_ & InternalFlags::kWaitableSync) && (--objects[i]->signal_ >= 0))) {
      // The object is signalled (with decremented signal count if needed), so the wait is
      // satisfied.
      earlyAbort = i;
      thread->state_ = Thread::State::kWaitAborted;
    } else {
      // Construct a wait block and insert it in the object's waiters list and the thread's
      // awaiting list.
      auto block = std::make_shared<WaitBlock>(objects[i], thread, i);
      objects[i]->waiters_.insert(block);
      thread->awaiting_.push_back(block);
    }
  }

  // If a timeout of 0 is specified and the wait has not been aborted, no signalled objects were
  // found. Clear all wait blocks and return -1, representing a timeout.
  if ((timeout == 0) && (thread->state_ != Thread::State::kWaitAborted)) {
    thread->processWaitBlocks(true);
    return -1;
  }

  // If a non-infinite, non-zero timeout is specified and no signalled object has been found, set
  // up a wait block and then set the thread's timer to the requested timeout value. The order is
  // important to ensure that the wait will be satisfied even if the timer expires immediately.
  if ((timeout > 0) && (timeout != -1) && (thread->state_ != Thread::State::kWaitAborted)) {
    auto timer = thread->timer_;

    {
      Lock::Region lock(timer->lock_);
      auto block = std::make_shared<WaitBlock>(timer, thread, -1);
      timer->waiters_.insert(block);
      thread->awaiting_.push_back(block);
    }

    timer->set(Timer::Type::kRelative, timeout);
  }

  // It is now time to commit to the wait. Once the wait is committed, the scheduler must
  // deschedule the thread, and the wait cannot abort. Additionally, this must occur at dispatch
  // level because any signalling objects will spin waiting for the state to change from
  // WaitCommitted to Waiting (which the scheduler sets after the thread is descheduled).
  {
    InterruptProtection::Region ipr(Irql::kDispatch);

    std::underlying_type<Thread::State>::type expected = Thread::State::kWaitProcessing;
    if (!thread->state_.compare_exchange_strong(expected, Thread::State::kWaitCommitted)) {
      ipr.lower();

      // If the thread was not in WaitProcessing, the wait must have been aborted.
      assert(expected == Thread::State::kWaitAborted);

      // Clear the wait blocks. Whether this counts as abandoning them turns on why the abort
      // happened, and the two reasons are opposite.
      //
      // With an early abort, the object that satisfies this wait was found already signalled in the
      // loop above and its count taken there. It has no wait block, and every block that does exist
      // belongs to an object this thread is not taking -- so all of them are abandoned, and the
      // index recorded at the time is the answer.
      //
      // Otherwise the abort is a signaller's doing: it took this thread out of WaitProcessing
      // precisely because it was handing it one of these objects. That block is the wait being
      // satisfied and its object is kept, exactly as on the committed path. Abandoning it would
      // give the count back to an object this thread is about to report having acquired, which
      // leaves the count one too high and the next waiter is let through on a signal that never
      // happened.
      int ret = thread->processWaitBlocks(earlyAbort != -1);
      if (earlyAbort != -1) {
        ret = earlyAbort;
      }

      return ret;
    }

    // Deschedule the thread and transition to Waiting.
    invokeScheduler(-1);
  }

  // At this point, the thread has exited the Waiting state and is now running again. Clear the
  // wait blocks.
  return thread->processWaitBlocks(false);
}

// Object lock must already be held when calling this function!
void Object::wake(int count) {
  assert(count >= 0);

  while (count && waiters_.size()) {
    --count;

    // Find a waiter to wake.
    auto itr = waiters_.begin();
    auto block = *itr;
    auto thread = block->thread;

    // Remove wait block from waiters list and mark it as signalled.
    waiters_.erase(itr);
    block->signalled = true;

  retry:
    std::underlying_type<Thread::State>::type expected = Thread::State::kWaitProcessing;
    if (thread->state_.compare_exchange_strong(expected, Thread::State::kWaitAborted) ||
        (expected == Thread::State::kWaitAborted) || (expected == Thread::State::kReady)) {
      // If the thread is still processing the wait, abort its wait so that it can complete
      // early. If the thread is already aborted or ready (meaning someone else got to it
      // first), continue processing the waiters list.
      continue;
    } else if (expected == Thread::State::kWaitCommitted) {
      // If the wait is committed but the thread is still running, spin until the state
      // changes.
      _mm_pause();
      goto retry;
    }

    expected = Thread::State::kWaiting;
    if (thread->state_.compare_exchange_strong(expected, Thread::State::kReady)) {
      // Attempt to transition the thread from the Waiting state to Ready. If this is
      // successful, place the thread on the ready queue.
      thread->addToRunQueue();
    } else {
      // Someone else got to it first.
      assert(expected == Thread::State::kReady);
    }
  }
}

uint64_t Object::write(const void *buffer, uint64_t length, uint64_t start) {
  throw NotImplementedException();
}

WaitBlock::WaitBlock(ObjectRef object, class Thread *thread, int number)
    : object(object), thread(thread), number(number), signalled(false) {}
} // namespace desktop::kernel
