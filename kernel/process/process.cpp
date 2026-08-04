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
      addressSpace_(std::move(addressSpace)), handles_(std::move(handles)), id_(id),
      imageName_(name), priority_(Priority::kNormal) {
  if (!id) {
    // The system process is the kernel, and the processor is already running in it. Nothing creates
    // it a second time, and the extra reference is what keeps it from ever being collected.
    currentPcb()->currentProcess = this;
    SystemProcess = this;
    reference();
  }

  initializationComplete();
}

// Releasing the address space releases everything in it, and the handle table releases every object
// a handle was holding open, so there is nothing to take apart here that the members do not do for
// themselves. What is left is the record of it: a process ends when the last reference to it goes,
// which is not somewhere a caller can see.
Process::~Process() { DbgPrintf("Process %u (%s) destroyed", id_, imageName_.c_str()); }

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

AddressSpace &Process::addressSpace() const { return *addressSpace_; }

unsigned Process::getId() { return id_; }

const std::string &Process::getImageName() const { return imageName_; }

physaddr_t Process::getPageDirectory() const { return addressSpace_->root(); }

Process::Priority Process::getPriority() { return priority_; }

HandleTable &Process::handles() { return *handles_; }

bool Process::isSystem() { return !id_; }

void Process::setPriority(Priority priority) {
  priority_ = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
