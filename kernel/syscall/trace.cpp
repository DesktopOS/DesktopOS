/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
    return SystemCallError::kAccess;
  }

  copyToUserAddressSpace(space.root(), previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
}

SystemCallError traceFlushKernel() {
  // Drained first. A scheduling record carries an identity and nothing else -- the scheduler has no
  // business copying a name on every switch -- so the names are added here, and a name appended to
  // a buffer that is already full is a name that is dropped. Which is what happened before this
  // drain was in front of it.
  kernel::traceFlushAll();

  // At passive level with nothing held, so walking the live list is allowed here and would not be
  // at the switch. A process that started and ended between two flushes is the only one that goes
  // unnamed, and the report says "process <id>" for it rather than inventing one.
  if (kernel::traceEnabled(TraceCategory::kSched)) {
    desktop::ProcessListEntry entries[kMaxProcessListBatch];
    uint64_t after = 0;

    for (;;) {
      auto reported = Process::list(after, entries, kMaxProcessListBatch);
      if (!reported) {
        break;
      }

      for (size_t index = 0; index < reported; ++index) {
        // The listed name is not null terminated, and traceRecord takes a C string.
        char name[kMaxProcessNameLength + 1];
        auto length = entries[index].nameLength;
        if (length > kMaxProcessNameLength) {
          length = kMaxProcessNameLength;
        }

        memcpy(name, entries[index].name, length);
        name[length] = '\0';

        kernel::traceRecord(TraceKind::kProcess, TraceCategory::kSched, name, 0, entries[index].id,
                            0);

        // The cursor is inclusive -- list() skips identities below it -- so the next batch starts
        // one past the last one reported rather than at it.
        after = entries[index].id + 1;
      }

      if (reported < kMaxProcessListBatch) {
        break;
      }
    }
  }

  kernel::traceFlushAll();
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
