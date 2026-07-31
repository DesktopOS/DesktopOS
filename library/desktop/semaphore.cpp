/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Semaphore synchronization object
 * Desktop Core Library
 ****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Semaphore Desktop::CreateSemaphore(const std::string &name, int flags, CreateObjectMode createMode,
                                   int signaled) {
  unsigned handle;
  param[0] = reinterpret_cast<unsigned>(name.c_str());
  param[1] = flags;
  param[2] = createMode;
  param[3] = signaled;
  param[4] = reinterpret_cast<unsigned>(&handle);
  SYSCALL(CREATE_SEMAPHORE);
  return Semaphore(handle);
}

Semaphore::Semaphore(unsigned handle) : Object(handle) { type = SEMAPHORE; }

Semaphore::Semaphore(const Semaphore &rhs) : Object(rhs) {}

Status Semaphore::Release() {
  param[0] = handle;
  SYSCALL(SEMAPHORE_RELEASE);
  return (Status)retval;
}
