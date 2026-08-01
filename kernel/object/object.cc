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
    : m_flags(flags), m_refCount(0), m_signal(signal) {
  if (isSet(flags, InternalFlags::kWaitableNotify | InternalFlags::kWaitableSync) || (signal < 0)) {
    throw InvalidParameterException();
  }

  //
  // Prevent the object from being opened until construction is complete.
  //
  m_flags |= InternalFlags::kDeletionInProgress;

  if (!path.empty()) {
    if (path[0] != '/') {
      throw InvalidParameterException();
    }

    m_name = path.substr(path.find_last_of('/') + 1);
    m_parent = internalOpen(path.substr(0, path.find_last_of('/')));
    m_parent->addChild(this);
  }
}

Object::~Object() {}

void Object::addChild(Object *object) {
  if (!isDirectory()) {
    throw NotADirectoryException();
  }

  Lock::Region lock(m_lock);

  if (m_children.count(object->m_name)) {
    throw AlreadyExistsException();
  }

  m_children[object->m_name] = object;
}

void Object::close() {
  int newRefCount = --m_refCount;
  if (!newRefCount &&
      ((m_flags & InternalFlags::kDeletionInProgress) || !(m_flags & InternalFlags::kPersistent))) {
    if (!m_name.empty()) {
      m_parent->removeChild(this);
    }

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

void Object::Delete() { m_flags |= InternalFlags::kDeletionInProgress; }

size_t Object::getAttribute(const std::string &name, void *buffer, size_t length) {
  throw NotFoundException();
}

std::vector<std::string> Object::getAttributeList() {
  std::vector<std::string> list;
  return getAttributeList(list);
}

std::vector<std::string> &Object::getAttributeList(std::vector<std::string> &list) { return list; }

const std::string &Object::getName() const { return m_name; }

std::string Object::getPath() const {
  std::string path = "/" + m_name;

  for (auto parent = m_parent; parent && parent->m_parent; parent = parent->m_parent) {
    path = "/" + parent->m_name + path;
  }

  return path;
}

uint64_t Object::getSize() const { return 0; }

void Object::initializationComplete() { m_flags ^= InternalFlags::kDeletionInProgress; }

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

    Lock::Region lock(object->m_lock, Lock::Access::kShared);
    if (!object->m_children.count(component)) {
      throw NotFoundException();
    }

    object = object->m_children[component];
    position = nextPosition + 1;
  }

  std::string name = path.substr(position);
  if (name.empty()) {
    throw InvalidParameterException();
  }

  Lock::Region lock(object->m_lock, Lock::Access::kShared);
  if (!object->m_children.count(name)) {
    throw NotFoundException();
  }

  //
  // If the object is being deleted (or constructed), act as if it does not exist.
  //
  object = object->m_children[name];
  if (object->m_flags & InternalFlags::kDeletionInProgress) {
    throw NotFoundException();
  }

  return object->makeShared();
}

void intrusivePtrAddRef(Object *object) { object->reference(); }

void intrusivePtrRelease(Object *object) { object->close(); }

bool Object::isDirectory() const { return (m_flags & InternalFlags::kDirectory); }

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

void Object::reference() { ++m_refCount; }

void Object::removeChild(Object *object) {
  Lock::Region lock(m_lock);
  m_children.erase(object->m_name);
}

void Object::setAttribute(const std::string &name, const void *buffer, size_t length,
                          AttributeFlags flags) {
  throw NotImplementedException();
}

int Object::signal(int count, int maxCount) {
  if ((m_flags & (InternalFlags::kWaitableNotify | InternalFlags::kWaitableSync)) == 0) {
    throw InvalidOperationException();
  }

  Lock::Region lock(m_lock);
  int oldCount = m_signal;

  //
  // WaitableNotify objects wake all waiters (and further attempts to wait succeed without
  // blocking). A signal of 1 represents a signalled object, and 0 represents non-signalled.
  //
  if (m_flags & InternalFlags::kWaitableNotify) {
    if (count != 1) {
      throw InvalidParameterException();
    }

    m_signal = 1;
    wake(INT_MAX);
  } else {
    //
    // WaitableSync objects wake up to as many waiters as specified by count. The signal is
    // incremented by count as well.
    //
    if ((count < 1) || ((m_signal + count) > maxCount)) {
      throw InvalidParameterException();
    }

    m_signal += count;

    //
    // Check for overflow.
    //
    if (m_signal <= 0) {
      assert(false);
      m_signal = INT_MAX;
    }

    //
    // Any count above zero must be discarded, since only threads which caused the count to
    // decrement below zero were blocked.
    //
    wake(count - std::max(m_signal, 0));
  }

  return oldCount;
}

void Object::unsignal() {
  if ((m_flags & InternalFlags::kWaitableNotify) == 0) {
    throw InvalidOperationException();
  }

  Lock::Region lock(m_lock);
  m_signal = 0;
}

bool Object::wait(int64_t timeout) {
  ObjectRef objects[1];
  objects[0] = makeShared();

  if (waitMultiple(1, objects, timeout) == 0) {
    //
    // The specified object was signalled.
    //
    return true;
  }

  //
  // The timeout was reached.
  //
  return false;
}

int Object::waitMultiple(int number, ObjectRef objects[], int64_t timeout) {
  for (int i = 0; i < number; ++i) {
    if ((objects[i]->m_flags & (InternalFlags::kWaitableNotify | InternalFlags::kWaitableSync)) ==
        0) {
      throw InvalidOperationException();
    }
  }

  auto thread = currentPcb()->CurrentThread;
  assert(thread->m_state == Thread::State::kRunning);

  //
  // Place the thread into the first wait state: WaitProcessing. In this state, the wait can be
  // aborted by finding a signalled object. It can also be aborted if an object for which a wait
  // block has already been constructed is signalled. A thread in WaitProcessing may be preempted
  // and placed on the ready queue, but its state will not change to Ready.
  //
  thread->m_state = Thread::State::kWaitProcessing;

  int earlyAbort = -1;
  for (int i = 0; i < number; ++i) {
    //
    // If the wait has been aborted (due to an object that the thread is attempting to wait on
    // being signalled), do not process further objects. There is no particular synchronization
    // requirement here -- aborting early is an optimization.
    //
    if (thread->m_state == Thread::State::kWaitAborted) {
      break;
    }

    //
    // All operations on object signal and waiter lists requires the object lock to be held.
    // The thread does not require a lock, as the thread itself (while running) is the only
    // actor to modify its awaiting list.
    //
    Lock::Region lock(objects[i]->m_lock);

    if (((objects[i]->m_flags & InternalFlags::kWaitableNotify) && (objects[i]->m_signal)) ||
        ((objects[i]->m_flags & InternalFlags::kWaitableSync) && (--objects[i]->m_signal >= 0))) {
      //
      // The object is signalled (with decremented signal count if needed), so the wait is
      // satisfied.
      //
      earlyAbort = i;
      thread->m_state = Thread::State::kWaitAborted;
    } else {
      //
      // Construct a wait block and insert it in the object's waiters list and the thread's
      // awaiting list.
      //
      auto block = std::make_shared<WaitBlock>(objects[i], thread, i);
      objects[i]->m_waiters.insert(block);
      thread->m_awaiting.push_back(block);
    }
  }

  //
  // If a timeout of 0 is specified and the wait has not been aborted, no signalled objects were
  // found. Clear all wait blocks and return -1, representing a timeout.
  //
  if ((timeout == 0) && (thread->m_state != Thread::State::kWaitAborted)) {
    thread->processWaitBlocks(true);
    return -1;
  }

  //
  // If a non-infinite, non-zero timeout is specified and no signalled object has been found, set
  // up a wait block and then set the thread's timer to the requested timeout value. The order is
  // important to ensure that the wait will be satisfied even if the timer expires immediately.
  //
  if ((timeout > 0) && (timeout != -1) && (thread->m_state != Thread::State::kWaitAborted)) {
    auto timer = thread->m_timer;

    {
      Lock::Region lock(timer->m_lock);
      auto block = std::make_shared<WaitBlock>(timer, thread, -1);
      timer->m_waiters.insert(block);
      thread->m_awaiting.push_back(block);
    }

    timer->set(Timer::Type::kRelative, timeout);
  }

  //
  // It is now time to commit to the wait. Once the wait is committed, the scheduler must
  // deschedule the thread, and the wait cannot abort. Additionally, this must occur at dispatch
  // level because any signalling objects will spin waiting for the state to change from
  // WaitCommitted to Waiting (which the scheduler sets after the thread is descheduled).
  //
  {
    InterruptProtection::Region ipr(Irql::kDispatch);

    std::underlying_type<Thread::State>::type expected = Thread::State::kWaitProcessing;
    if (!thread->m_state.compare_exchange_strong(expected, Thread::State::kWaitCommitted)) {
      ipr.lower();

      //
      // If the thread was not in WaitProcessing, the wait must have been aborted.
      //
      assert(expected == Thread::State::kWaitAborted);

      //
      // Since the wait has aborted, clear all wait blocks. If the abort happened in the
      // earlier processing loop, there will not be a wait block for that object, so the
      // object index stored at that time must be returned to the caller.
      //
      int ret = thread->processWaitBlocks(true);
      if (earlyAbort != -1) {
        ret = earlyAbort;
      }

      return ret;
    }

    //
    // Deschedule the thread and transition to Waiting.
    //
    invokeScheduler(-1);
  }

  //
  // At this point, the thread has exited the Waiting state and is now running again. Clear the
  // wait blocks.
  //
  return thread->processWaitBlocks(false);
}

//
// Object lock must already be held when calling this function!
//
void Object::wake(int count) {
  assert(count >= 0);

  while (count && m_waiters.size()) {
    --count;

    //
    // Find a waiter to wake.
    //
    auto itr = m_waiters.begin();
    auto block = *itr;
    auto thread = block->Thread;

    //
    // Remove wait block from waiters list and mark it as signalled.
    //
    m_waiters.erase(itr);
    block->Signalled = true;

  retry:
    std::underlying_type<Thread::State>::type expected = Thread::State::kWaitProcessing;
    if (thread->m_state.compare_exchange_strong(expected, Thread::State::kWaitAborted) ||
        (expected == Thread::State::kWaitAborted) || (expected == Thread::State::kReady)) {
      //
      // If the thread is still processing the wait, abort its wait so that it can complete
      // early. If the thread is already aborted or ready (meaning someone else got to it
      // first), continue processing the waiters list.
      //
      continue;
    } else if (expected == Thread::State::kWaitCommitted) {
      //
      // If the wait is committed but the thread is still running, spin until the state
      // changes.
      //
      _mm_pause();
      goto retry;
    }

    expected = Thread::State::kWaiting;
    if (thread->m_state.compare_exchange_strong(expected, Thread::State::kReady)) {
      //
      // Attempt to transition the thread from the Waiting state to Ready. If this is
      // successful, place the thread on the ready queue.
      //
      thread->addToRunQueue();
    } else {
      //
      // Someone else got to it first.
      //
      assert(expected == Thread::State::kReady);
    }
  }
}

uint64_t Object::write(const void *buffer, uint64_t length, uint64_t start) {
  throw NotImplementedException();
}

WaitBlock::WaitBlock(ObjectRef object, class Thread *thread, int number)
    : Object(object), Thread(thread), Number(number), Signalled(false) {}
} // namespace desktop::kernel
