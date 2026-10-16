/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Suspensions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/process.h>
#include <base/system/thread.h>

namespace desktop::base {

class SuspensionRef;

// A thread or process kept stopped for as long as this is open; see threadSuspend and
// processSuspend. Closing the last handle lets it run again.
using Suspension = Owned<SuspensionRef>;

class SuspensionRef : public ObjectRef<SuspendTag, SuspensionRef> {
public:
  using ObjectRef::ObjectRef;

  // Suspends a thread. Needs ThreadRights::kSuspend.
  static Suspension of(ThreadHandle thread) {
    SuspendHandle handle;
    check(threadSuspend(thread, &handle));
    return Suspension(handle);
  }

  // Suspends every thread of a process. Needs ProcessRights::kInspect.
  static Suspension of(ProcessHandle process) {
    SuspendHandle handle;
    check(processSuspend(process, &handle));
    return Suspension(handle);
  }
};
} // namespace desktop::base
