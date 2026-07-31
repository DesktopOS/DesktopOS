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

Thread Desktop::CreateThread(void (*address)(), int flags, Process ps, ThreadPriority priority) {
  unsigned handle;
  param[0] = reinterpret_cast<unsigned>(address);
  param[1] = flags;
  param[2] = ps.handle;
  param[3] = priority;
  param[4] = reinterpret_cast<unsigned>(&handle);
  SYSCALL(CREATE_THREAD);
  return Thread(handle);
}

Thread::Thread(unsigned handle) : Object(handle) { type = THREAD; }

Thread::Thread(const Thread &rhs) : Object(rhs) {}

unsigned Thread::GetAbsolutePriority() {
  param[0] = handle;
  SYSCALL(THREAD_GET_ABSOLUTE_PRIORITY);
  return retval;
}

unsigned Thread::GetPriority() {
  param[0] = handle;
  SYSCALL(THREAD_GET_PRIORITY);
  return retval;
}

unsigned Thread::GetProcessingTime() {
  param[0] = handle;
  SYSCALL(THREAD_GET_PROCESSING_TIME);
  return retval;
}

void Thread::Resume() {
  param[0] = handle;
  SYSCALL(THREAD_RESUME);
}

void Thread::SetPriority(ThreadPriority priority) {
  param[0] = handle;
  param[1] = priority;
  SYSCALL(THREAD_SET_PRIORITY);
}

void Thread::Suspend() {
  param[0] = handle;
  SYSCALL(THREAD_SUSPEND);
}

void Thread::Terminate() {
  param[0] = handle;
  SYSCALL(THREAD_TERMINATE);
}

Thread *Desktop::GetCurrentThread() {
  SYSCALL(PS_GET_CURRENT_THREAD);
  return new Thread(retval);
}
