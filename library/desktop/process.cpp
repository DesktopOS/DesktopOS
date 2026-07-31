/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Thread object
 * Desktop Core Library
 ****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Process Desktop::CreateProcess(const std::string &name, int flags, char **args, Priority priority) {
  unsigned handle;
  param[0] = reinterpret_cast<unsigned>(name.c_str());
  param[1] = flags;
  param[2] = reinterpret_cast<unsigned>(args);
  param[3] = priority;
  param[4] = reinterpret_cast<unsigned>(&handle);
  SYSCALL(CREATE_PROCESS);
  return Process(handle);
}

Process::Process(unsigned handle) : Object(handle) { type = PROCESS; }

Process::Process(const Process &rhs) : Object(rhs) {}

unsigned Process::GetMemoryUsage() {
  param[0] = handle;
  SYSCALL(PROCESS_GET_MEMORY_USAGE);
  return retval;
}

unsigned Process::GetPriority() {
  param[0] = handle;
  SYSCALL(PROCESS_GET_PRIORITY);
  return retval;
}

unsigned Process::GetProcessingTime() {
  param[0] = handle;
  SYSCALL(PROCESS_GET_PROCESSING_TIME);
  return retval;
}

void Process::SetPriority(Priority priority) {
  param[0] = handle;
  param[1] = priority;
  SYSCALL(PROCESS_SET_PRIORITY);
}

Status Process::Terminate() {
  param[0] = handle;
  SYSCALL(PROCESS_TERMINATE);
  return (Status)retval;
}

int Process::GetArguments(char *args[]) {
  param[0] = handle;
  param[1] = (unsigned)args;
  SYSCALL(PROCESS_GET_ARGUMENTS);
  return retval;
}

Process *Desktop::GetCurrentProcess() {
  SYSCALL(PS_GET_CURRENT_PROCESS);
  return new Process(retval);
}

Process *Process::GetParentProcess() {
  param[0] = handle;
  SYSCALL(PROCESS_GET_PARENT_PROCESS);
  return new Process(retval);
}

void Process::GetProcessName(char *name) {
  param[0] = handle;
  param[1] = (unsigned)name;
  SYSCALL(PROCESS_GET_PROCESS_NAME);
}

void Process::GetWorkingDirectory(char *path) {
  param[0] = handle;
  param[1] = (unsigned)path;
  SYSCALL(PROCESS_GET_WORKING_DIRECTORY);
}
