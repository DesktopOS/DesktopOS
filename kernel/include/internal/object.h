/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/object.h>
#include <desktop/process.h>
#include <desktop/types.h>
#include <internal/handle_table.h>
#include <memory>

namespace desktop::kernel {
struct WaitBlock {
  WaitBlock(ObjectRef object, Thread *thread, int number);

  ObjectRef object;
  Thread *thread;
  int number;
  bool signalled;
};

typedef std::shared_ptr<WaitBlock> WaitBlockRef;
} // namespace desktop::kernel
