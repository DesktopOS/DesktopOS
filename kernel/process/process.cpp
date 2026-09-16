/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"

namespace desktop::kernel {

std::atomic<unsigned> NextId(0);
static Process *SystemProcess;

Process::Process(unsigned id, unsigned parentId, const std::string &name,
                 AddressSpaceRef addressSpace, std::unique_ptr<HandleTable> handles)
    : Object(Kind::kBroadcast), addressSpace_(std::move(addressSpace)), exitCode_(0),
      handles_(std::move(handles)), id_(id), parentId_(parentId), imageName_(name),
      priority_(Priority::kNormal), state_(State::kRunning) {
  if (!id) {
    // The system process is the kernel, and the processor is already running in it. Nothing creates
    // it a second time, and the extra reference is what keeps it from ever being collected.
    currentPcb()->currentProcess = this;
    SystemProcess = this;
    reference();
  }
}

// A process that ran has already given everything up in teardown, so what runs here is the members
// releasing whatever teardown did not: the handle table of a process that never had a thread, and
// the address space of one that was never torn down at all. What is left is the record of it -- the
// object outlives the process, for as long as a handle names it.
namespace {

// Every process that still has an address space. Walked by largest() and by list(), and by
// nothing else.
boost::intrusive::list<Process, boost::intrusive::base_hook<ProcessHook>> Live;
Spinlock LiveLock;

void leaveLive(Process &process) {
  Spinlock::Region lock(LiveLock);
  if (process.ProcessHook::is_linked()) {
    Live.erase(Live.iterator_to(process));
  }
}
} // namespace

Process::~Process() {
  assert(threads_.empty());

  // Here as well as in teardown, because a process that never got a thread never reaches teardown:
  // processCreate makes an empty one and nothing says a caller has to put a thread in it before
  // dropping the last handle. Leaving it on the list would be a walk over freed memory.
  leaveLive(*this);
}

AddressSpaceRef Process::nextRunningSpace(uint64_t after, uint64_t &id) {
  AddressSpaceRef found;

  Spinlock::Region lock(LiveLock);
  for (auto &process : Live) {
    if ((process.id_ <= after) || (process.state_ != State::kRunning)) {
      continue;
    }

    auto space = process.addressSpace_;
    if (!space || space->isSystem()) {
      continue;
    }

    if (!found || (process.id_ < id)) {
      id = process.id_;
      found = space;
    }
  }

  return found;
}

ProcessRef Process::largest() {
  ProcessRef victim;
  uint64_t most = 0;

  Spinlock::Region lock(LiveLock);
  for (auto &process : Live) {
    // Already dying, so its memory is on its way back without anybody asking again.
    if (process.state_ != State::kRunning) {
      continue;
    }

    auto space = process.addressSpace_;
    if (!space || space->isSystem()) {
      continue;
    }

    // What ending it would return: the frames it owns outright, and the memory its compressed pages
    // occupy -- which is what those pages cost the machine and not what they would cost if they
    // were still pages.
    //
    // Both halves matter. Leaving compression out entirely would make it a way to hide from the
    // killer rather than a way to be smaller. Counting a compressed page as a whole frame is worse
    // in the other direction and was tried: a process whose memory had compressed ten to one looked
    // ten times larger than it was, so the sweep saving it from being killed is what got it killed.
    auto held = space->privatePages() + space->compressedBytes() / kPageSize;
    if (held > most) {
      most = held;
      victim = ProcessRef(&process);
    }
  }

  return victim;
}

// The two enumerations are written out separately -- one is the kernel's and one is the system
// call's -- so the cast below is only correct while they agree. Saying so here is what makes
// adding a state to either one a compile error rather than a process reported as the wrong thing.
static_assert(static_cast<uint32_t>(Process::State::kRunning) ==
              static_cast<uint32_t>(desktop::ProcessListState::kRunning));
static_assert(static_cast<uint32_t>(Process::State::kExiting) ==
              static_cast<uint32_t>(desktop::ProcessListState::kExiting));
static_assert(static_cast<uint32_t>(Process::State::kExited) ==
              static_cast<uint32_t>(desktop::ProcessListState::kExited));

void Process::describe(Process &process, desktop::ProcessListEntry &into) {
  into = {};
  into.id = process.id_;
  into.parentId = process.parentId_;

  // Read through the member rather than through addressSpace(), which throws once teardown has
  // released it. A process is taken off the live list after its address space is dropped and not
  // before, so a walk can find one in between and has to report it as what it is: still here, and
  // holding nothing.
  if (auto space = process.addressSpace_) {
    into.residentPages = space->residentPages();
    into.privatePages = space->privatePages();
    into.tablePages = space->tablePages();
  }

  into.threadCount = process.getThreadCount();
  into.processorMicroseconds = process.getProcessorMicroseconds();
  into.state = static_cast<desktop::ProcessListState>(process.state_);
  into.priority = static_cast<uint8_t>(process.priority_);
  into.system = !process.id_;

  // Truncated rather than refused. The name is a diagnostic and the bound here is the one
  // processCreate accepts, so this only ever shortens a name the kernel itself made.
  auto length = std::min(process.imageName_.size(), desktop::kMaxProcessNameLength);
  into.nameLength = static_cast<uint8_t>(length);
  memcpy(into.name, process.imageName_.data(), length);
}

size_t Process::list(uint64_t after, desktop::ProcessListEntry *into, size_t count) {
  size_t reported = 0;

  // The kernel first, and not from the live list: createSystemProcess never joins it, so a walk
  // alone would report no kernel at all. It is identity zero and every other identity is above it,
  // so putting it first is also what keeps the answer ascending.
  if (!after && count) {
    describe(*system(), into[reported++]);
  }

  Spinlock::Region lock(LiveLock);
  for (auto &process : Live) {
    if (reported == count) {
      break;
    }

    // Ascending, because creation is a push_back and identities come off one counter -- which is
    // what makes an identity a position rather than a search key. A process that ended since the
    // last call is simply not here any more, which is what enumerating a live system means.
    if (process.id_ < after) {
      continue;
    }

    // Everything describe() reads is either immutable or a relaxed atomic load, which is what lets
    // it run with this lock held. Nothing here allocates and nothing here takes a second lock.
    describe(process, into[reported++]);
  }

  return reported;
}

void Process::describe(Thread &thread, desktop::ThreadListEntry &into) {
  into = {};
  into.id = thread.getId();
  into.processorMicroseconds = thread.getProcessorMicroseconds();
  into.priority = static_cast<int32_t>(thread.getPriority());
  into.absolutePriority = thread.getAbsolutePriority();
  into.servicingPager = thread.servicingPager();

  switch (thread.getState()) {
  case Thread::kCreating:
    into.state = desktop::ThreadListState::kStarting;
    break;

  case Thread::kReady:
    into.state = desktop::ThreadListState::kReady;
    break;

  case Thread::kRunning:
    into.state = desktop::ThreadListState::kRunning;
    break;

  case Thread::kTerminating:
  case Thread::kTerminated:
    into.state = desktop::ThreadListState::kEnding;
    break;

  // Everything else is a way of being about to stop running, and the differences between them are
  // the scheduler's own business. See the note on ThreadListState.
  default:
    into.state = desktop::ThreadListState::kWaiting;
    break;
  }
}

bool Process::listThreads(uint64_t id, uint64_t after, desktop::ThreadListEntry *into, size_t count,
                          size_t &reported) {
  reported = 0;

  // The kernel is not on the live list, so it is found the way list() finds it.
  ProcessRef found;
  if (!id) {
    found = ProcessRef(system());
  } else {
    Spinlock::Region lock(LiveLock);
    for (auto &process : Live) {
      if (process.id_ == id) {
        found = ProcessRef(&process);
        break;
      }
    }
  }

  if (!found) {
    return false;
  }

  // Asked only now, with the live list let go. threads() takes the process's own lock and
  // allocates a vector, and neither may happen inside the live list's spinlock.
  for (const auto &thread : found->threads()) {
    if (reported == count) {
      break;
    }

    if (thread->getId() < after) {
      continue;
    }

    describe(*thread, into[reported++]);
  }

  return true;
}

ProcessRef Process::create(const std::string &name, unsigned parentId) {
  if (name.empty()) {
    throw InvalidParameterException();
  }

  // Built before the object exists, because the constructor must not be able to throw.
  auto space = AddressSpace::create();
  auto handles = std::make_unique<HandleTable>();

  auto created = (new Process(NextId++, parentId, name, std::move(space), std::move(handles)))
                     ->makeShared<Process>();

  {
    Spinlock::Region lock(LiveLock);
    Live.push_back(*created);
  }

  return created;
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

  return (new Process(id, 0, "Kernel", std::move(space), std::move(handles)))
      ->makeShared<Process>();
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
  Spinlock::Region lock(lock_);

  // A process that is already ending takes no new threads. Without this, a thread created in the
  // window between the exit and the last of the existing threads reaching the reaper would be
  // missed by the sweep and would keep the process alive with nothing left to terminate it.
  if (state_ != State::kRunning) {
    throw InvalidOperationException();
  }

  threads_.push_back(*thread);
  threadCount_.store(threads_.size(), std::memory_order_relaxed);
}

void Process::removeThread(Thread *thread) {
  Spinlock::Region lock(lock_);

  // Asked rather than assumed, which is what std::list::remove did here before: erasing what is not
  // on the list would walk a hook naming nothing. Every road to the reaper goes through create, and
  // so through addThread, so there is no thread this is expected to refuse -- but the check costs a
  // load and the alternative to being wrong about that is a panic.
  if (thread->ThreadProcessHook::is_linked()) {
    threads_.erase(threads_.iterator_to(*thread));
  }

  threadCount_.store(threads_.size(), std::memory_order_relaxed);
}

std::vector<ThreadRef> Process::threads() {
  std::vector<ThreadRef> snapshot;

  Spinlock::Region lock(lock_);
  snapshot.reserve(threads_.size());

  for (auto &thread : threads_) {
    // Safe to reference under the lock: a thread is taken out of the list while it still holds the
    // references it was started with, so nothing in here is at a reference count of zero.
    snapshot.push_back(thread.makeShared<Thread>());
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
    Spinlock::Region lock(lock_);
    if (state_ != State::kRunning) {
      return;
    }

    exitCode_ = code;
    state_ = State::kExiting;
  }

  // Over a snapshot rather than the list itself: requestTerminate takes the lock again for a thread
  // that never ran, and a thread that is running takes it on its own way out. The snapshot is a
  // vector, so this is an allocation on the path that an out-of-memory kill takes -- which is what
  // the reserve is for.
  MemoryReserve::Region reserve;

  for (const auto &thread : threads()) {
    thread->requestTerminate();
  }
}

long Process::getExitCode() const { return exitCode_; }

Process::State Process::getState() const { return state_; }

void Process::teardown() {
  // Everything this does is a release, and the reason a process is being torn down may well be that
  // the machine ran out of memory -- which is exactly when the destructors below have to be able to
  // allocate. See MemoryReserve.
  MemoryReserve::Region reserve;

  AddressSpaceRef released;

  {
    Spinlock::Region lock(lock_);

    // Whether the thread that just died was the last one is decided here, under the lock a thread
    // being created takes, rather than by the reaper looking first and acting after. Moving to
    // kExited in the same critical section is what refuses a thread created from this moment on.
    if (!threads_.empty() || (state_ == State::kExited)) {
      return;
    }

    state_ = State::kExited;
    released.swap(addressSpace_);
  }

  // Off the list before anything is released, so that nothing looking for something to end can pick
  // one whose memory is already going back.
  leaveLive(*this);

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

  // What a holder of a handle to this process has been waiting for. A process is a broadcast
  // object, so every waiter wakes and a later wait is satisfied without blocking.
  signal();
}

unsigned Process::getId() { return id_; }

unsigned Process::getParentId() { return parentId_; }

const std::string &Process::getImageName() const { return imageName_; }

physaddr_t Process::getPageDirectory() const { return addressSpace().root(); }

Process::Priority Process::getPriority() { return priority_; }

HandleTable &Process::handles() { return *handles_; }

bool Process::isSystem() { return !id_; }

namespace {
// What the inter-processor call runs on each processor, itself included: reload the I/O permission
// bitmap from whatever process is running there. A processor running some other process reloads
// what that one holds, which is what it already had.
void reloadIoPortsWorker(void *) { setIoPortPermissions(currentPcb()->currentProcess); }
} // namespace

bool Process::grantIoPorts(uint32_t base, uint32_t count) {
  {
    Spinlock::Region lock(lock_);

    auto at = ioPortRangeCount_.load(std::memory_order_relaxed);
    if (at == kMaxIoPortRanges) {
      return false;
    }

    // The entry before the count that covers it, so that a switch on another processor either does
    // not see the range at all or sees all of it.
    ioPortRanges_[at] = {base, count};
    ioPortRangeCount_.store(at + 1, std::memory_order_release);
  }

  // Every processor, not only this one. A thread of this process may already be running elsewhere,
  // and it was switched in against a bitmap that predates this grant.
  ipiCall(reloadIoPortsWorker);
  return true;
}

void Process::setPriority(Priority priority) {
  priority_ = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
