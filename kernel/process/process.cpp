/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Process object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"

#include <kernel/power.h>

namespace desktop::kernel {

static Process *SystemProcess;

Process::Process(uint64_t id, uint64_t parentId, const std::string &name,
                 AddressSpaceRef addressSpace, std::unique_ptr<HandleTable> handles,
                 AttentionRef attention)
    : Object(Wait::kSignalled, kSignalReady, 0, 0, id), addressSpace_(std::move(addressSpace)),
      exitCode_(0), handles_(std::move(handles)), attention_(std::move(attention)),
      parentId_(parentId), created_(getMonotonicTicks()), imageName_(name),
      priority_(Priority::kNormal), state_(State::kRunning) {
  if (!id) {
    // The system process is the kernel, which this processor is already running. It is created
    // once, and the extra reference keeps it from ever being destroyed.
    currentPcb()->currentProcess = this;
    SystemProcess = this;
    reference();
  }
}

// A process that ran has already released its resources in teardown. This only releases what
// teardown did not: the handle table of a process that never had a thread, and the address space of
// one never torn down. The object itself outlives the process while a handle refers to it.
namespace {

// Every process that still has an address space. Walked only by largest() and list().
boost::intrusive::list<Process, boost::intrusive::base_hook<ProcessHook>> Live;
Spinlock LiveLock{"live processes"};

void leaveLive(Process &process) {
  Spinlock::Region lock(LiveLock);
  if (process.ProcessHook::is_linked()) {
    Live.erase(Live.iterator_to(process));
  }
}
} // namespace

Process::~Process() {
  assert(threads_.empty());

  // Also done in teardown, but a process that never had a thread never reaches teardown
  // (processCreate makes an empty process, and the caller may drop it without adding a thread).
  // Leaving it listed would leave freed memory on the list.
  leaveLive(*this);

  // Likewise: a loader may already have charged it pagesets that another process maps.
  if (addressSpace_ && addressSpace_->account()) {
    addressSpace_->account()->close();
  }
}

AddressSpaceRef Process::nextRunningSpace(uint64_t after, uint64_t &id) {
  AddressSpaceRef found;

  Spinlock::Region lock(LiveLock);
  for (auto &process : Live) {
    if ((process.getId() <= after) || (process.state_ != State::kRunning)) {
      continue;
    }

    auto space = process.addressSpace_;
    if (!space || space->isSystem()) {
      continue;
    }

    if (!found || (process.getId() < id)) {
      id = process.getId();
      found = space;
    }
  }

  return found;
}

ProcessRef Process::largest() {
  // Referenced only once chosen: replacing a referenced candidate would drop a reference under
  // LiveLock, and if it were the last, the destructor would take LiveLock again.
  Process *victim = nullptr;
  uint64_t most = 0;

  Spinlock::Region lock(LiveLock);
  for (auto &process : Live) {
    // Already exiting, so its memory is already being returned. An essential process is never
    // ended for memory: the machine cannot run on without it, so ending it would restart the
    // machine rather than make room. See processSetEssential.
    if ((process.state_ != State::kRunning) || process.isEssential()) {
      continue;
    }

    auto space = process.addressSpace_;
    if (!space || space->isSystem()) {
      continue;
    }

    // What ending it would free: the frames it owns (its own, its page tables', and those of the
    // pagesets charged to it), plus the bytes its compressed pages occupy (not what they would
    // occupy uncompressed) and the kernel memory charged to it.
    //
    // Compressed pages matter both ways. Ignoring them would let compression hide a process from
    // the killer. Counting each as a whole frame goes wrong the other way: a process whose memory
    // compressed ten to one looked ten times larger, so being compressed to save memory got it
    // killed. Pagesets matter because otherwise memory kept in one is invisible here.
    //
    // A pageset someone else also maps is not freed by ending this process; its charge moves to
    // that mapper, which a later kill then finds.
    auto held = space->privatePages() + space->tablePages();
    auto bytes = space->compressedBytes();
    if (auto *account = space->account()) {
      held += account->pagesetPages();
      bytes += account->pagesetCompressedBytes() + account->kernelBytes();
    }
    held += bytes / kPageSize;
    if (held > most) {
      most = held;
      victim = &process;
    }
  }

  // A process whose last reference is gone is waiting in its destructor to leave the list.
  if (!victim || !victim->tryReference()) {
    return nullptr;
  }

  return ProcessRef(victim, false);
}

// The kernel's and the system call's enumerations are defined separately, so the cast below is only
// correct while they agree. These asserts make adding a state to either one a compile error.
static_assert(static_cast<uint32_t>(Process::State::kRunning) ==
              static_cast<uint32_t>(desktop::ProcessListState::kRunning));
static_assert(static_cast<uint32_t>(Process::State::kExiting) ==
              static_cast<uint32_t>(desktop::ProcessListState::kExiting));
static_assert(static_cast<uint32_t>(Process::State::kExited) ==
              static_cast<uint32_t>(desktop::ProcessListState::kExited));

void Process::describe(Process &process, desktop::ProcessListEntry &into) {
  into = {};
  into.id = process.getId();
  into.parentId = process.parentId_;

  // Read the member rather than calling addressSpace(), which throws after teardown. A process
  // leaves the live list after its address space is dropped, so a walk can see it in between and
  // should report it as present but holding nothing.
  if (auto space = process.addressSpace_) {
    into.residentPages = space->residentPages();
    into.privatePages = space->privatePages();
    into.tablePages = space->tablePages();
    into.compressedPages = space->compressedPages();
    into.lazyPages = space->lazyPages();
    into.ownedPages = space->ownedPages();
    if (auto *account = space->account()) {
      into.pagesetPages = account->pagesetPages();
      into.pagesetCompressedPages = account->pagesetCompressedPages();
      into.kernelBytes = account->kernelBytes();
    }
  }

  // The kernel's mappings are not counted in an address space; it holds memory through the direct
  // map and the pool. What it holds is what it took for itself, which a process listing would
  // otherwise show as nothing.
  if (!process.getId()) {
    into.residentPages = kernelPageCount();
    into.privatePages = into.residentPages;
    into.ownedPages = into.residentPages;
    into.tablePages = kernelPageCount(KernelUse::kTables);
  }

  into.threadCount = process.getThreadCount();
  into.processorMicroseconds = process.getProcessorMicroseconds();
  into.createdNanoseconds = process.getCreated() * 1000;
  into.state = static_cast<desktop::ProcessListState>(process.state_);
  into.priority = static_cast<uint8_t>(process.priority_.load(std::memory_order_relaxed));
  into.system = !process.getId();
  into.essential = process.isEssential();

  // Truncated rather than refused. The name is diagnostic and processCreate enforces the same
  // bound, so this only shortens names the kernel created.
  auto length = std::min(process.imageName_.size(), desktop::kMaxProcessNameLength);
  into.nameLength = static_cast<uint8_t>(length);
  memcpy(into.name, process.imageName_.data(), length);
}

size_t Process::list(uint64_t after, desktop::ProcessListEntry *into, size_t count) {
  size_t reported = 0;

  // The kernel comes first and is not on the live list, so it is added explicitly. It has ID zero,
  // below every other, which keeps the result ascending.
  if (!after && count) {
    describe(*system(), into[reported++]);
  }

  Spinlock::Region lock(LiveLock);
  for (auto &process : Live) {
    if (reported == count) {
      break;
    }

    // Ascending, since creation appends and IDs come from one counter, so an ID works as a
    // position. A process that has exited since the last call is simply absent.
    if (process.getId() < after) {
      continue;
    }

    // describe() only reads immutable fields and relaxed atomics, so it can run under this lock. It
    // neither allocates nor takes another lock.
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
  into.systemCalls = thread.getSystemCalls();
  thread.copyName(into.name);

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

  // Every other state is some form of stopping; the distinctions are internal to the scheduler. See
  // ThreadListState.
  default:
    into.state = desktop::ThreadListState::kWaiting;
    break;
  }
}

bool Process::listThreads(uint64_t id, uint64_t after, desktop::ThreadListEntry *into, size_t count,
                          size_t &reported) {
  reported = 0;

  // The kernel is not on the live list, so it is found as in list().
  ProcessRef found;
  if (!id) {
    found = ProcessRef(system());
  } else {
    Spinlock::Region lock(LiveLock);
    for (auto &process : Live) {
      // A process whose last reference is gone is waiting in its destructor to leave the list.
      if ((process.getId() == id) && process.tryReference()) {
        found = ProcessRef(&process, false);
        break;
      }
    }
  }

  if (!found) {
    return false;
  }

  // Only after releasing the live list: threads() takes the process's lock and allocates, and
  // neither may happen under the live list's spinlock.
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

ProcessRef Process::create(const std::string &name, uint64_t parentId) {
  if (name.empty()) {
    throw InvalidParameterException();
  }

  // Created before the object, because the constructor must not throw. The ID first, since the
  // address space records whose it is.
  auto id = allocateId();
  auto space = AddressSpace::create(id);
  auto handles = std::make_unique<HandleTable>(space->account());
  auto attention = Attention::create();

  auto created =
      (new Process(id, parentId, name, std::move(space), std::move(handles), std::move(attention)))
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
  auto handles = std::make_unique<HandleTable>(space->account());

  // ID zero, which isSystem checks for. Taken from the shared counter rather than written as a
  // literal, since every object shares it and skipping it would give out zero twice.
  auto id = allocateId();
  assert(!id);

  // No attention object: nothing can post to the kernel, and its threads never take events.
  return (new Process(id, 0, "Kernel", std::move(space), std::move(handles), AttentionRef()))
      ->makeShared<Process>();
}

Process *Process::system() { return SystemProcess; }

AddressSpace &Process::addressSpace() const {
  // Released by teardown, so a caller holding a handle to a process that has exited finds it gone.
  // One holding a handle to a process that is exiting could also see it released after this check,
  // which is why such callers use addressSpaceRef() instead.
  if (!addressSpace_) {
    throw InvalidOperationException();
  }

  return *addressSpace_;
}

AddressSpaceRef Process::addressSpaceRef() {
  Spinlock::Region lock(lock_);
  return addressSpace_;
}

MemoryAccountRef Process::account() {
  Spinlock::Region lock(lock_);
  return addressSpace_ ? MemoryAccountRef(addressSpace_->account()) : nullptr;
}

void Process::addThread(Thread *thread) {
  Spinlock::Region lock(lock_);

  // An exiting process accepts no new threads. Otherwise a thread created between the exit and the
  // last existing thread reaching the reaper would be missed and keep the process alive with
  // nothing to end it.
  if (state_ != State::kRunning) {
    throw InvalidOperationException();
  }

  threads_.push_back(*thread);
  threadCount_.store(threads_.size(), std::memory_order_relaxed);
}

void Process::removeThread(Thread *thread) {
  Spinlock::Region lock(lock_);

  // Checked rather than assumed: erasing an unlinked hook would corrupt the list. Every thread goes
  // through create and so addThread, so this should never be false, but the check costs one load
  // and being wrong would panic.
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
    // Safe to reference under the lock: a thread leaves the list while it still holds the
    // references it was started with, so nothing here has a count of zero.
    snapshot.push_back(thread.makeShared<Thread>());
  }

  return snapshot;
}

void Process::makeInitial() {
  initial_ = true;
  setEssential(true);
}

void Process::exit(long code) {
  // The kernel cannot be stopped. Only the system process has ID zero, and its threads (the idle
  // threads and the reaper) never return to ring three, so they could never be terminated.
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

  // Iterate over a snapshot rather than the list: requestTerminate retakes the lock for a thread
  // that never ran, and a running thread takes it on its way out. The snapshot allocates on the
  // out-of-memory kill path, which is what the reserve is for.
  MemoryReserve::Region reserve;

  for (const auto &thread : threads()) {
    thread->requestTerminate();
  }
}

void Process::postAttention(uint32_t events) {
  long code = 0;
  if (!attention_ || !attention_->post(events, code)) {
    return;
  }

  exit(code);

  // As processTerminate: a thread ending its own process is one of those just asked to end.
  if (this == currentProcess()) {
    terminateCurrentThread();
  }
}

long Process::getExitCode() const { return exitCode_; }

Process::State Process::getState() const { return state_; }

void Process::teardown() {
  // Everything here releases memory, and the process may be ending because memory ran out, which is
  // exactly when the destructors below need to allocate. See MemoryReserve.
  MemoryReserve::Region reserve;

  AddressSpaceRef released;
  AttentionRef report;
  ExceptionStageRecord stages[kExceptionStages];

  {
    Spinlock::Region lock(lock_);

    // Whether the thread that just exited was the last is decided here, under the lock that thread
    // creation takes. Moving to kExited in the same critical section refuses any thread created
    // from now on.
    if (!threads_.empty() || (state_ == State::kExited)) {
      return;
    }

    state_ = State::kExited;
    released.swap(addressSpace_);
    report.swap(exitReport_);

    // Exception channels too, released with the handles below: nothing can raise an exception any
    // more, and the kernel's end of a channel whose reader is this process would otherwise keep
    // the queued exceptions, their threads and so this process alive.
    for (size_t i = 0; i < kExceptionStages; ++i) {
      stages[i] = std::move(exceptionStages_[i]);
    }
  }

  // Leave the live list before releasing anything, so nothing picks a process whose memory is
  // already being freed.
  leaveLive(*this);

  // Handles first, then the address space. A handle can refer to a reservation in this address
  // space, and releasing the reservation unmaps its pages; the other order would free the tables
  // under it.
  //
  // This also breaks handles the process held to itself or its own threads, which are reference
  // cycles that reference counting alone would never free.
  handles_->clear();
  for (auto &stage : stages) {
    stage.channel = nullptr;
  }

  // Kept past the address space, which may be destroyed below, to close it afterwards.
  MemoryAccountRef account(released ? released->account() : nullptr);

  // Dropped outside the lock and after the handles, since a destructor can run arbitrary kernel
  // code. If this is the last reference, it moves every processor off the tables and frees every
  // page in the lower half.
  released = nullptr;

  // Last, so the pagesets that this process's own mappings and handles kept alive are already gone,
  // and what is left is mapped elsewhere: each moves to its oldest surviving mapper. See memory.md.
  if (account) {
    account->close();
  }

  // A process is a broadcast object, so every waiter wakes and later waits are satisfied
  // immediately.
  signal();

  // After signalling, so a launcher woken by this finds the exit code to collect. The default for
  // a child that ended drops it, so this never ends the launcher.
  if (report) {
    long ignored = 0;
    (void)report->post(kSignalChild, ignored);
  }

  // The Loader supervises every other process and restarts the machine when an essential one ends,
  // but nothing supervises the Loader. Without it no program can start or open a service, so the
  // machine is restarted here, on the reaper, with what the board provides. Nothing is flushed:
  // the sequence that would flush volumes runs in services the Loader reached.
  if (initial_) {
    reportPrintf("%s (process %llu), which the machine cannot run without, ended with code %#lx; "
                 "restarting the machine",
                 imageName_.c_str(), static_cast<unsigned long long>(getId()), exitCode_);
    machineReset();
    panic("The machine could not be restarted after the Loader ended");
  }
}

void Process::reportExitTo(AttentionRef to) {
  {
    Spinlock::Region lock(lock_);
    if (state_ != State::kExited) {
      exitReport_ = std::move(to);
      return;
    }
  }

  long ignored = 0;
  (void)to->post(kSignalChild, ignored);
}

void Process::fillInfo(ObjectInfo &info) {
  info.process.parentId = parentId_;
  info.process.createdNanoseconds = created_ * 1000;
  info.process.priority = static_cast<uint8_t>(priority_.load(std::memory_order_relaxed));

  // The caller's own process includes the caller's current quantum. The current quanta of its other
  // running threads, and of any other process's, are not counted until they end.
  if (this == currentProcess()) {
    uint64_t thread = 0;
    Thread::runningTotals(thread, info.process.processorMicroseconds);
  } else {
    info.process.processorMicroseconds = getProcessorMicroseconds();
  }
}

const std::string &Process::getImageName() const { return imageName_; }

physaddr_t Process::getPageDirectory() const { return addressSpace().root(); }

Process::Priority Process::getPriority() { return priority_.load(std::memory_order_relaxed); }

HandleTable &Process::handles() { return *handles_; }

bool Process::isSystem() { return !getId(); }

namespace {
// Run on every processor, including this one: reload the I/O permission bitmap from the process
// running there. Processors running other processes just reload what they already had.
void reloadIoPortsWorker(void *) { setIoPortPermissions(currentPcb()->currentProcess); }
} // namespace

bool Process::grantIoPorts(uint32_t base, uint32_t count) {
  {
    Spinlock::Region lock(lock_);

    // A range an earlier grant covers takes no entry, so a driver asking twice for the same ports
    // does not use up its ranges.
    auto at = ioPortRangeCount_.load(std::memory_order_relaxed);
    for (unsigned i = 0; i < at; ++i) {
      const auto &held = ioPortRanges_[i];
      if ((base >= held.base) && (uint64_t{base} + count <= uint64_t{held.base} + held.count)) {
        return true;
      }
    }

    if (at == kMaxIoPortRanges) {
      return false;
    }

    // Write the entry before the count that covers it, so a switch on another processor sees either
    // none of the range or all of it.
    ioPortRanges_[at] = {base, count};
    ioPortRangeCount_.store(at + 1, std::memory_order_release);
  }

  // Every processor, since a thread of this process may already be running elsewhere with a bitmap
  // that predates this grant.
  ipiCall(reloadIoPortsWorker);
  return true;
}

void Process::setPriority(Priority priority) { Thread::setProcessPriority(*this, priority); }
} // namespace desktop::kernel
