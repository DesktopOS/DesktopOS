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
      m_args(args), m_id(id), m_priority(Priority::kNormal) {
  if (id) {
    load(path);
  } else {
    currentPcb()->CurrentProcess = this;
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

unsigned Process::getId() { return m_id; }

Process::Priority Process::getPriority() { return m_priority; }

bool Process::isSystem() { return !m_id; }

void Process::load(const std::string &path) { throw NotImplementedException(); }

void Process::setPriority(Priority priority) {
  m_priority = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
