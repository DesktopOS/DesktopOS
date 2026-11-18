/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include <algorithm>
#include <kernel/system.h>
#include <kernel/trace.h>
#include <memory>
#include <new>
#include <string.h>

// The kernel side of common-include/base/system/trace.h.
namespace desktop::kernel::syscall {

SystemCallError traceControl(uint64_t categories, uint64_t *previous) {
  uint64_t was = 0;
  auto result = kernel::traceSetCategories(categories, &was);
  if (result != SystemCallError::kSuccess) {
    return result;
  }

  if (!previous) {
    return SystemCallError::kSuccess;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, previous)) {
    return SystemCallError::kFault;
  }

  space.copyIn(previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
}

namespace {
// Records the name of each of a process's threads that has one.
void nameThreads(uint64_t process, TraceCategory category) {
  // Few at a time, since each entry carries a 64-byte name and this is on the kernel stack.
  constexpr size_t kBatch = 8;
  desktop::ThreadListEntry entries[kBatch];
  uint64_t after = 0;

  for (;;) {
    size_t reported = 0;
    if (!Process::listThreads(process, after, entries, kBatch, reported) || !reported) {
      return;
    }

    for (size_t index = 0; index < reported; ++index) {
      auto &entry = entries[index];
      entry.name[sizeof(entry.name) - 1] = '\0';
      if (entry.name[0]) {
        kernel::traceRecord(TraceKind::kThread, category, entry.name, entry.id, process, 0);
      }

      // listThreads includes the cursor ID, as list() does.
      after = entry.id + 1;
    }

    if (reported < kBatch) {
      return;
    }
  }
}

// Records the name of every live process and of each of its threads, and the objects each has
// placed, into the buffers. Samples and scheduling records carry only IDs (the scheduler should not
// copy names on every switch), so a drain adds them first. At passive level with nothing held, so
// walking the live list is allowed here, unlike at the switch. Only a process or thread that
// started and exited between two drains goes unnamed, and the report shows its number. `always`
// records them whether or not a category that needs them is still on, for a reader that switched
// sampling off before draining.
void nameProcesses(bool always) {
  auto sampling = always || kernel::traceEnabled(TraceCategory::kSample);
  if (kernel::traceEnabled(TraceCategory::kSched) || sampling) {
    desktop::ProcessListEntry entries[kMaxProcessListBatch];
    uint64_t after = 0;

    for (;;) {
      auto reported = Process::list(after, entries, kMaxProcessListBatch);
      if (!reported) {
        break;
      }

      for (size_t index = 0; index < reported; ++index) {
        // The listed name is not NUL-terminated, but traceRecord needs a C string.
        char name[kMaxProcessNameLength + 1];
        auto length = entries[index].nameLength;
        if (length > kMaxProcessNameLength) {
          length = kMaxProcessNameLength;
        }

        memcpy(name, entries[index].name, length);
        name[length] = '\0';

        auto category = sampling ? TraceCategory::kSample : TraceCategory::kSched;
        kernel::traceRecord(TraceKind::kProcess, category, name, 0, entries[index].id, 0);
        nameThreads(entries[index].id, category);

        // list() includes the cursor ID, so the next batch starts one past the last ID reported.
        after = entries[index].id + 1;
      }

      if (reported < kMaxProcessListBatch) {
        break;
      }
    }
  }

  // The objects every live process has placed, again. Each was recorded when it was labelled, but
  // that record may have been dropped from a full buffer, and these are what samples are named by.
  if (sampling) {
    uint64_t id = 0;
    while (auto space = Process::nextRunningSpace(id, id)) {
      space->traceImages(always);
    }
  }
}
} // namespace

SystemCallError traceFlushKernel() {
  // Flush first, since a name appended to a full buffer would be dropped.
  auto result = kernel::traceFlushAll();
  if (result != SystemCallError::kSuccess) {
    return result;
  }

  nameProcesses(false);
  return kernel::traceFlushAll();
}

SystemCallError traceReadKernel(SystemHandle system, bool name, void *buffer, size_t *length) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kReadLog)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  size_t capacity = 0;
  if (!isWritable(space, length) || !space.copyOut(&capacity, length, sizeof(capacity)) ||
      !isUserRange(buffer, capacity)) {
    return SystemCallError::kFault;
  }

  // Through the kernel heap rather than the stack, since a reader asks for tens of kilobytes at a
  // time, and not past what one RPC reply carries, which is all the Logger relays.
  constexpr size_t kMostAtOnce = 64 * 1024;
  capacity = std::min(capacity, kMostAtOnce);
  std::unique_ptr<char[]> staged(new (std::nothrow) char[capacity ? capacity : 1]);
  if (!staged) {
    return SystemCallError::kNoMemory;
  }

  if (name) {
    nameProcesses(true);
  }

  size_t copied = 0;
  auto result = kernel::traceRead(staged.get(), capacity, copied);
  if (result != SystemCallError::kSuccess) {
    return result;
  }

  if (copied && !isWritable(space, buffer, copied)) {
    return SystemCallError::kFault;
  }

  if (copied) {
    space.copyIn(buffer, staged.get(), copied);
  }
  space.copyIn(length, &copied, sizeof(copied));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
