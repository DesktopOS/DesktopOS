/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/process.h>

namespace desktop::kernel {

std::atomic<unsigned> NextId(0);
static Process *SystemProcess;

Process::Process(unsigned id, const std::string &name, AddressSpaceRef addressSpace,
                 std::unique_ptr<HandleTable> handles)
    : Object("/System/Processes/" + std::to_string(id),
             InternalFlags::kDirectory | InternalFlags::kWaitableNotify),
      addressSpace_(std::move(addressSpace)), exitCode_(0), handles_(std::move(handles)), id_(id),
      imageName_(name), priority_(Priority::kNormal), state_(State::kRunning) {
  if (!id) {
    // The system process is the kernel, and the processor is already running in it. Nothing creates
    // it a second time, and the extra reference is what keeps it from ever being collected.
    currentPcb()->currentProcess = this;
    SystemProcess = this;
    reference();
  }

  initializationComplete();
}

// A process that ran has already given everything up in teardown, so what runs here is the members
// releasing whatever teardown did not: the handle table of a process that never had a thread, and
// the address space of one that was never torn down at all. What is left is the record of it -- the
// object outlives the process, for as long as a handle names it.
Process::~Process() {
  assert(threads_.empty());
  DbgPrintf("Process %u (%s) destroyed", id_, imageName_.c_str());
}

ProcessRef Process::create(const std::string &name) {
  if (name.empty()) {
    throw InvalidParameterException();
  }

  // Built before the object exists, because the constructor must not be able to throw.
  auto space = AddressSpace::create();
  auto handles = std::make_unique<HandleTable>();

  return (new Process(NextId++, name, std::move(space), std::move(handles)))->makeShared<Process>();
}

ProcessRef Process::createSystemProcess() {
  if (SystemProcess) {
    throw InvalidOperationException();
  }

  auto space = AddressSpace::createSystem();
  auto handles = std::make_unique<HandleTable>();

  // Identifier zero, which is what isSystem tests for. It comes off the shared counter rather than
  // being written as a literal, because processes and threads draw their identifiers from the same
  // one and skipping it would hand zero out twice.
  auto id = NextId++;
  assert(!id);

  return (new Process(id, "Kernel", std::move(space), std::move(handles)))->makeShared<Process>();
}

Process *Process::system() { return SystemProcess; }

AddressSpace &Process::addressSpace() const {
  // Released by teardown. Only a caller holding a handle to a process that has already exited can
  // get here, since a process still running has threads and a process with threads has an address
  // space for them to run in.
  if (!addressSpace_) {
    throw InvalidOperationException();
  }

  return *addressSpace_;
}

void Process::addThread(Thread *thread) {
  Lock::Region lock(lock_);

  // A process that is already ending takes no new threads. Without this, a thread created in the
  // window between the exit and the last of the existing threads reaching the reaper would be
  // missed by the sweep and would keep the process alive with nothing left to terminate it.
  if (state_ != State::kRunning) {
    throw InvalidOperationException();
  }

  threads_.push_back(thread);
}

bool Process::removeThread(Thread *thread) {
  Lock::Region lock(lock_);
  threads_.remove(thread);
  return threads_.empty();
}

std::vector<ThreadRef> Process::threads() {
  std::vector<ThreadRef> snapshot;

  Lock::Region lock(lock_);
  snapshot.reserve(threads_.size());

  for (auto thread : threads_) {
    // Safe to reference under the lock: a thread is taken out of the list while it still holds the
    // references it was started with, so nothing in here is at a reference count of zero.
    snapshot.push_back(thread->makeShared<Thread>());
  }

  return snapshot;
}

void Process::exit(long code) {
  // The kernel is not a process that can be asked to stop. Nothing but the system process has
  // identifier zero, and the threads it owns -- the idle threads and the reaper -- never return to
  // ring three, so there is no point at which they could be terminated.
  if (isSystem()) {
    throw InvalidOperationException();
  }

  {
    Lock::Region lock(lock_);
    if (state_ != State::kRunning) {
      return;
    }

    exitCode_ = code;
    state_ = State::kExiting;
  }

  DbgPrintf("Process %u (%s) exiting with code %ld", id_, imageName_.c_str(), code);

  // Over a snapshot rather than the list itself: requestTerminate takes the lock again for a thread
  // that never ran, and a thread that is running takes it on its own way out.
  for (const auto &thread : threads()) {
    thread->requestTerminate();
  }
}

long Process::getExitCode() const { return exitCode_; }

Process::State Process::getState() const { return state_; }

void Process::teardown() {
  AddressSpaceRef released;

  {
    Lock::Region lock(lock_);

    // Whether the thread that just died was the last one is decided here, under the lock a thread
    // being created takes, rather than by the reaper looking first and acting after. Moving to
    // kExited in the same critical section is what refuses a thread created from this moment on.
    if (!threads_.empty() || (state_ == State::kExited)) {
      return;
    }

    state_ = State::kExited;
    released.swap(addressSpace_);
  }

  // Every handle first, and the address space after. A handle can name a reservation in this very
  // address space, and releasing the reservation is what takes its pages down; the other order
  // would free the tables out from under it.
  //
  // This is also what breaks a handle the process held to itself or to one of its own threads. Such
  // a handle is a reference cycle, and reference counting alone never reaches it.
  handles_->clear();

  // Dropped outside the lock, and after the handles, for the same reason they are released with no
  // lock held: a destructor is arbitrary kernel code. If this is the last reference, it gets every
  // processor off the tables and then frees every page in the lower half.
  released = nullptr;

  DbgPrintf("Process %u (%s) exited with code %ld", id_, imageName_.c_str(), exitCode_);

  // What a holder of a handle to this process has been waiting for. The object is kWaitableNotify,
  // so every waiter wakes and a later wait is satisfied without blocking.
  signal();
}

unsigned Process::getId() { return id_; }

const std::string &Process::getImageName() const { return imageName_; }

physaddr_t Process::getPageDirectory() const { return addressSpace().root(); }

Process::Priority Process::getPriority() { return priority_; }

HandleTable &Process::handles() { return *handles_; }

bool Process::isSystem() { return !id_; }

void Process::setPriority(Priority priority) {
  priority_ = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
