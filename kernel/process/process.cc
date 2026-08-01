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

Process::Process(unsigned id, const std::string &path, std::vector<std::string> &args)
    : Object("/System/Processes/" + std::to_string(id),
             InternalFlags::kDirectory | InternalFlags::kWaitableNotify),
      args_(args), id_(id), priority_(Priority::kNormal) {
  if (id) {
    load(path);
  } else {
    currentPcb()->currentProcess = this;
    SystemProcess = this;
    reference();
  }

  initializationComplete();
}

Process::~Process() {}

ProcessRef Process::Create(const std::string &path, std::vector<std::string> args) {
  //
  // Only the initial system process may have an empty path.
  //
  if (path.empty() && SystemProcess) {
    throw InvalidParameterException();
  }

  return (new Process(NextId++, path, args))->makeShared<Process>();
}

unsigned Process::getId() { return id_; }

Process::Priority Process::getPriority() { return priority_; }

bool Process::isSystem() { return !id_; }

void Process::load(const std::string &path) { throw NotImplementedException(); }

void Process::setPriority(Priority priority) {
  priority_ = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
