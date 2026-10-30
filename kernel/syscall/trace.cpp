/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include <kernel/trace.h>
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

SystemCallError traceFlushKernel() {
  // Flush first. Scheduling records and samples carry only IDs (the scheduler should not copy names
  // on every switch), so process names are added here, and a name appended to a full buffer would
  // be dropped.
  kernel::traceFlushAll();

  // At passive level with nothing held, so walking the live list is allowed here, unlike at the
  // switch. Only a process that started and exited between two flushes goes unnamed, and the report
  // shows "process <id>" for it.
  auto sampling = kernel::traceEnabled(TraceCategory::kSample);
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

        kernel::traceRecord(TraceKind::kProcess,
                            sampling ? TraceCategory::kSample : TraceCategory::kSched, name, 0,
                            entries[index].id, 0);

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
      space->traceImages();
    }
  }

  kernel::traceFlushAll();
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
