/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include "../memory/memory_int.h"

#include <algorithm>
#include <kernel/boot.h>
#include <kernel/boot_variables.h>

#include <kernel/commandline.h>
#include <kernel/compress.h>
#include <kernel/energy.h>
#include <kernel/heap.h>
#include <kernel/idle.h>
#include <kernel/package.h>
#include <kernel/placement.h>
#include <kernel/power.h>
#include <kernel/pressure.h>
#include <kernel/processor.h>
#include <kernel/system.h>

// The kernel side of common-include/base/system/system.h.
namespace desktop::kernel::syscall {

SystemCallError systemMemoryInfo(desktop::SystemMemoryInfo *info) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, info)) {
    return SystemCallError::kFault;
  }

  // Built here and copied out in one piece. Each counter is read separately without a lock, so they
  // describe moments a few instructions apart rather than one instant.
  desktop::SystemMemoryInfo answer = {
      .totalPages = totalPageCount(),
      .freePages = freePageCount(),
      .pageSize = kPageSize,
      .kernelHeapPages = kernelPageCount(KernelUse::kHeap),
      .kernelHeapBytesInUse = heapBytesInUse(),
      .kernelStackPages = kernelPageCount(KernelUse::kStacks),
      .kernelTablePages = kernelPageCount(KernelUse::kTables),
      .kernelDevicePages = kernelPageCount(KernelUse::kDevices),
      .reservedPages = reservedPageCount(),
      .cachedPages = cachedPageCount(),
      .dirtyPages = dirtyPageCount(),
      .lazyPages = lazyPageCount(),
      .availablePages = availablePageCount(),
      .compressedPages = compressedPageCount(),
      .storePages = compressedStorePages(),
      .compressions = compressionCount(),
      .decompressions = decompressionCount(),
      .quickDecompressions = quickDecompressionCount(),
      .incompressiblePages = incompressibleCount(),
      .drops = dropCount(),
      .quickRefetches = quickRefetchCount(),
      .pressure = memoryPressure(),
      .faultReclaims = faultReclaimCount(),
      .unattributedPages = unattributedPagesetPages(),
  };

  // The sum of the parts as read, rather than a fifth read, so the parts always add up to it.
  answer.kernelPages = answer.kernelHeapPages + answer.kernelStackPages + answer.kernelTablePages +
                       answer.kernelDevicePages;

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError systemProcessorInfo(desktop::SystemProcessorInfo *entries, size_t *count,
                                    uint64_t *upMicroseconds) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxProcessorInfoCount, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, upMicroseconds) ||
      !isWritable(space, entries, capacity * sizeof(*entries))) {
    return SystemCallError::kFault;
  }

  // The fields the uptime bounds, staged so it can be read after them. The per-state figures are
  // read while copying out instead, keeping the kernel stack buffer small.
  struct Staged {
    ProcessorControlBlock *block;
    uint64_t idleMicroseconds;
    uint64_t runningProcessId;
    uint64_t quantumStart;
  };
  Staged staged[desktop::kMaxProcessorInfoCount];
  size_t written = 0;
  for (unsigned number = 0; (number < processorCount()) && (written < capacity); ++number) {
    auto *block = pcb(number);
    if (!block) {
      continue;
    }

    // Relaxed loads with no lock, so the process ID and quantum start below are not read together;
    // an answer can pair a new process with an old start. See SystemProcessorInfo.
    staged[written] = {
        .block = block,
        .idleMicroseconds = block->idleMicroseconds.load(std::memory_order_relaxed),
        .runningProcessId = block->runningProcessId.load(std::memory_order_relaxed),
        .quantumStart = block->quantumStart.load(std::memory_order_relaxed),
    };
    ++written;
  }

  // Read the uptime once, and last. Once, because callers compute ratios against it and reading it
  // per processor would measure each against a different moment. Last, because it must be no
  // earlier than the counters above: read first, a processor starting a quantum or accumulating
  // idle time during the walk would report a value past the uptime, and a caller subtracting would
  // underflow.
  auto now = getMonotonicTicks();

  // Clamp as well, to make it a guarantee. The ordering above suffices where processors share one
  // counter (aarch64), but on x86_64 each processor reads its own TSC, and two need not agree to
  // the microsecond. A start later than the uptime is reported as the uptime, so the difference is
  // zero rather than huge.
  for (size_t index = 0; index < written; ++index) {
    const auto &entry = staged[index];
    desktop::SystemProcessorInfo answer = {
        .number = entry.block->number,
        .idleMicroseconds = std::min(entry.idleMicroseconds, now),
        .runningProcessId = entry.runningProcessId,
        .quantumStart = std::min(entry.quantumStart, now),
        .ipiCalls = entry.block->ipiCalls.load(std::memory_order_relaxed),
        .performanceState = entry.block->performance.reported.load(std::memory_order_relaxed),
        .hardwareRequest = entry.block->performance.reportedRequest.load(std::memory_order_relaxed),
        .referenceMegahertz = entry.block->performance.countsCycles ? referenceCycleMegahertz() : 0,
        .activeCycles = entry.block->performance.activeCycles.load(std::memory_order_relaxed),
        .referenceCycles = entry.block->performance.referenceCycles.load(std::memory_order_relaxed),
        .coreKind = static_cast<desktop::SystemCoreKind>(entry.block->placement.kind),
        .capacity = entry.block->placement.capacity,
    };
    for (size_t state = 0; state < desktop::kMaxPerformanceStates; ++state) {
      answer.performanceStateMicroseconds[state] =
          entry.block->performance.busyIn[state].load(std::memory_order_relaxed);
    }
    for (size_t state = 0; state < desktop::kMaxIdleStates; ++state) {
      answer.idleStateEntries[state] =
          entry.block->idleStateEntries[state].load(std::memory_order_relaxed);
      answer.idleStateMicroseconds[state] =
          entry.block->idleStateMicroseconds[state].load(std::memory_order_relaxed);
    }
    space.copyIn(entries + index, &answer, sizeof(answer));
  }

  space.copyIn(upMicroseconds, &now, sizeof(now));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemEnergyInfo(desktop::SystemEnergyInfo *info, desktop::SystemCoreEnergy *cores,
                                 size_t *count, uint64_t *upMicroseconds) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxProcessorInfoCount, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, info) || !isWritable(space, upMicroseconds) ||
      !isWritable(space, cores, capacity * sizeof(*cores))) {
    return SystemCallError::kFault;
  }

  desktop::SystemCoreEnergy staged[desktop::kMaxProcessorInfoCount] = {};
  desktop::SystemEnergyInfo read = {};
  size_t written = 0;
  if (auto error = readEnergy(read, staged, capacity, written);
      error != SystemCallError::kSuccess) {
    return error;
  }

  // Last, like systemProcessorInfo's, so a rate computed against it covers what was read.
  auto now = getMonotonicTicks();

  space.copyIn(cores, staged, written * sizeof(*staged));
  space.copyIn(info, &read, sizeof(read));
  space.copyIn(upMicroseconds, &now, sizeof(now));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemPackageInfo(desktop::SystemPackageInfo *info, uint64_t *upMicroseconds) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, info) || !isWritable(space, upMicroseconds)) {
    return SystemCallError::kFault;
  }

  desktop::SystemPackageInfo read = {};
  if (auto error = readPackage(read); error != SystemCallError::kSuccess) {
    return error;
  }

  // Last, like systemEnergyInfo's.
  auto now = getMonotonicTicks();

  space.copyIn(info, &read, sizeof(read));
  space.copyIn(upMicroseconds, &now, sizeof(now));
  return SystemCallError::kSuccess;
}

SystemCallError systemProcessorTemperatures(desktop::SystemProcessorTemperature *entries,
                                            size_t *count) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxProcessorInfoCount, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, entries, capacity * sizeof(*entries))) {
    return SystemCallError::kFault;
  }

  desktop::SystemProcessorTemperature staged[desktop::kMaxProcessorInfoCount] = {};
  size_t written = 0;
  if (auto error = readProcessorTemperatures(staged, capacity, written);
      error != SystemCallError::kSuccess) {
    return error;
  }

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemPerformanceLevels(desktop::SystemPerformanceLevels *entries, size_t *count) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxProcessorInfoCount, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, entries, capacity * sizeof(*entries))) {
    return SystemCallError::kFault;
  }

  desktop::SystemPerformanceLevels staged[desktop::kMaxProcessorInfoCount] = {};
  size_t written = 0;
  if (auto error = readPerformanceLevels(staged, capacity, written);
      error != SystemCallError::kSuccess) {
    return error;
  }

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemRegionInfo(desktop::SystemRegionInfo *entries, size_t *count) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxRegionInfoCount, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, entries, capacity * sizeof(*entries))) {
    return SystemCallError::kFault;
  }

  // Staged on the kernel stack, which bounds the count. regionInfo copies under the allocator's
  // lock, and copying out to a user pointer, which can fault, must not happen under it.
  desktop::SystemRegionInfo staged[desktop::kMaxRegionInfoCount];
  auto written = regionInfo(staged, capacity);

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemPoolInfo(desktop::SystemPoolInfo *info) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, info)) {
    return SystemCallError::kFault;
  }

  desktop::SystemPoolInfo answer;
  poolInfo(answer);

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError systemBootSource(desktop::SystemBootSource *source) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, source)) {
    return SystemCallError::kFault;
  }

  desktop::SystemBootSource found{};
  if (!boot::bootSource(found)) {
    return SystemCallError::kNotFound;
  }

  space.copyIn(source, &found, sizeof(found));
  return SystemCallError::kSuccess;
}

SystemCallError systemCommandLine(char *buffer, size_t *length) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (!isWritable(space, length) || !space.copyOut(&capacity, length, sizeof(capacity))) {
    return SystemCallError::kFault;
  }

  auto line = commandLine();
  size_t size = strlen(line) + 1;
  if (capacity < size) {
    space.copyIn(length, &size, sizeof(size));
    return SystemCallError::kBufferTooSmall;
  }

  if (!isWritable(space, buffer, size)) {
    return SystemCallError::kFault;
  }

  space.copyIn(buffer, line, size);
  space.copyIn(length, &size, sizeof(size));
  return SystemCallError::kSuccess;
}

SystemCallError systemPressureObject(desktop::PressureHandle *pressure) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Validated before creating the handle, since the handle would leak if it could not be reported.
  if (!isWritable(space, pressure)) {
    return SystemCallError::kFault;
  }

  PressureHandle handle(caller.handles().add(Pressure::instance(), PressureRights::kAll));
  space.copyIn(pressure, &handle, sizeof(handle));
  return SystemCallError::kSuccess;
}

SystemCallError systemSimulateShortage(uint64_t pages, uint64_t *previous) {
#ifdef DBG
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, previous)) {
    return SystemCallError::kFault;
  }

  // Refused rather than clamped: a shortage larger than the machine is a caller bug, and clamping
  // would hide it.
  if (pages > totalPageCount()) {
    return SystemCallError::kOutOfBounds;
  }

  auto was = setSimulatedShortage(pages);
  space.copyIn(previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
#else
  // Production kernels never simulate memory pressure. The call exists in both builds so the
  // numbers of later calls do not shift; only the result differs.
  (void)pages;
  (void)previous;
  return SystemCallError::kNoCall;
#endif
}

SystemCallError systemIdleStates(SystemHandle system, uint32_t firmwareId,
                                 const desktop::IdleState *states, size_t count) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kProcessorPower)) {
    return SystemCallError::kAccessDenied;
  }

  if (count > desktop::kMaxIdleStates) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  desktop::IdleState copied[desktop::kMaxIdleStates] = {};
  if (count && !space.copyOut(copied, states, count * sizeof(*states))) {
    return SystemCallError::kFault;
  }

  unsigned number = 0;
  if (auto found = machineProcessorNumber(firmwareId, number); found != SystemCallError::kSuccess) {
    return found;
  }

  return setIdleStates(number, copied, count);
}

SystemCallError systemPerformanceStates(SystemHandle system, uint32_t firmwareId,
                                        uint32_t controlRegister,
                                        const desktop::PerformanceState *states, size_t count,
                                        uint32_t limit) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kProcessorPower)) {
    return SystemCallError::kAccessDenied;
  }

  if (count > desktop::kMaxPerformanceStates) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  desktop::PerformanceState copied[desktop::kMaxPerformanceStates] = {};
  if (count && !space.copyOut(copied, states, count * sizeof(*states))) {
    return SystemCallError::kFault;
  }

  unsigned number = 0;
  if (auto found = machineProcessorNumber(firmwareId, number); found != SystemCallError::kSuccess) {
    return found;
  }

  return setPerformanceStates(number, controlRegister, copied, count, limit);
}

SystemCallError systemPerformancePreference(SystemHandle system,
                                            desktop::PerformancePreference preference) {
  SystemRights rights;
  if (!currentProcess()->handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kProcessorPower)) {
    return SystemCallError::kAccessDenied;
  }

  auto result = setPerformancePreference(preference);
  if (result == SystemCallError::kSuccess) {
    setPlacementPreference(preference);
  }
  return result;
}

SystemCallError systemPower(SystemHandle system, desktop::SystemPowerAction action) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kPowerOff)) {
    return SystemCallError::kAccessDenied;
  }

  switch (action) {
  case desktop::SystemPowerAction::kOff:
    machinePowerOff();
    break;
  case desktop::SystemPowerAction::kReset:
    machineReset();
    break;
  case desktop::SystemPowerAction::kStopping:
    machineWatchdogStop();
    return SystemCallError::kSuccess;
  default:
    return SystemCallError::kInvalid;
  }

  // Both only return if the machine has no such path. Nothing was stopped and the caller is still
  // running, which kNoCall reports.
  return SystemCallError::kNoCall;
}

SystemCallError systemSuspend(SystemHandle system, uint32_t pm1aControl, uint32_t pm1bControl) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kPowerOff)) {
    return SystemCallError::kAccessDenied;
  }

  return machineSuspend(pm1aControl, pm1bControl);
}

SystemCallError systemSuspendToIdle(SystemHandle system, const uint32_t *wakeLines, size_t count,
                                    desktop::SystemIdleWake *wake) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kPowerOff)) {
    return SystemCallError::kAccessDenied;
  }

  if (count > desktop::kMaxWakeLines) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  uint32_t lines[desktop::kMaxWakeLines] = {};
  if ((count && !space.copyOut(lines, wakeLines, count * sizeof(*lines))) ||
      !isWritable(space, wake)) {
    return SystemCallError::kFault;
  }

  desktop::SystemIdleWake woke = {};
  auto result = machineSuspendToIdle(lines, count, woke);
  if (result == SystemCallError::kSuccess) {
    space.copyIn(wake, &woke, sizeof(woke));
  }
  return result;
}

namespace {

// Whether a call may reach a boot variable, and the variable is one.
SystemCallError checkBootVariable(SystemHandle system, desktop::BootVariable variable,
                                  uint32_t number) {
  SystemRights rights;
  if (!currentProcess()->handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kBootVariables)) {
    return SystemCallError::kAccessDenied;
  }

  switch (variable) {
  case desktop::BootVariable::kEntry:
    return (number > 0xffff) ? SystemCallError::kInvalid : SystemCallError::kSuccess;
  case desktop::BootVariable::kOrder:
    return number ? SystemCallError::kInvalid : SystemCallError::kSuccess;
  }
  return SystemCallError::kInvalid;
}
} // namespace

SystemCallError bootVariableRead(SystemHandle system, desktop::BootVariable variable,
                                 uint32_t number, void *buffer, size_t size, size_t *actual) {
  auto result = checkBootVariable(system, variable, number);
  if (result != SystemCallError::kSuccess) {
    return result;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, actual)) {
    return SystemCallError::kFault;
  }

  // The firmware writes to kernel memory, which a fault cannot interrupt.
  std::vector<uint8_t> local(std::min(size, desktop::kMaxBootVariable));
  size_t length = local.size();
  result = machineBootVariableRead(variable, static_cast<uint16_t>(number), local.data(), length);
  if ((result != SystemCallError::kSuccess) && (result != SystemCallError::kBufferTooSmall)) {
    return result;
  }

  if (result == SystemCallError::kSuccess) {
    space.copyIn(buffer, local.data(), length);
  }
  space.copyIn(actual, &length, sizeof(length));
  return result;
}

SystemCallError bootVariableWrite(SystemHandle system, desktop::BootVariable variable,
                                  uint32_t number, const void *buffer, size_t size) {
  auto result = checkBootVariable(system, variable, number);
  if (result != SystemCallError::kSuccess) {
    return result;
  }

  if (size > desktop::kMaxBootVariable) {
    return SystemCallError::kOutOfBounds;
  }
  if (!size && (variable == desktop::BootVariable::kOrder)) {
    return SystemCallError::kInvalid;
  }

  std::vector<uint8_t> local(size);
  if (!currentProcess()->addressSpace().copyOut(local.data(), buffer, size)) {
    return SystemCallError::kFault;
  }
  return machineBootVariableWrite(variable, static_cast<uint16_t>(number), local.data(), size);
}
} // namespace desktop::kernel::syscall
