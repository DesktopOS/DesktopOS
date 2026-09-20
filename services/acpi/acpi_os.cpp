/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPICA operating system layer
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/ioport.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/system/time.h>
#include <base/vmar.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <pthread.h>
#include <time.h>
#include <vector>

// ACPICA declares these at global scope with C linkage, so they cannot be defined inside
// desktop::acpi the way the rest of the service is.
using namespace desktop;
using namespace desktop::base;

namespace {
constexpr size_t kPageSize = 0x1000;

uint64_t RootPointer;

// Physical memory ACPICA has asked to reach, mapped once and kept.
//
// The kernel's layer could hand back a direct-map pointer for anything that was RAM and map only
// what was not. There is no direct map here, so every access is a pageset and a mapping -- and
// ACPICA reads and writes single registers by physical address, one call each. Keeping the mapping
// is what stops that from being a pair of system calls per register access.
//
// Nothing is ever unmapped. What ACPI describes is a bounded set of tables and register windows,
// and holding a few dozen pages for the life of the service costs less than deciding when the last
// user of one has gone.
struct Mapping {
  uint64_t base;
  size_t size;
  Vmar vmar;
  Pageset pageset;
  uint8_t *address;
};

std::vector<Mapping> Mappings;
pthread_mutex_t MappingsLock = PTHREAD_MUTEX_INITIALIZER;

// Maps the pages holding `length` bytes at `where`, or answers one that already covers them.
uint8_t *mapPhysical(uint64_t where, size_t length) {
  auto base = where & ~uint64_t{kPageSize - 1};
  auto size = ((where + length + kPageSize - 1) & ~uint64_t{kPageSize - 1}) - base;

  pthread_mutex_lock(&MappingsLock);
  for (const auto &mapping : Mappings) {
    if ((base >= mapping.base) && (base + size <= mapping.base + mapping.size)) {
      auto address = mapping.address + (where - mapping.base);
      pthread_mutex_unlock(&MappingsLock);

      return address;
    }
  }
  pthread_mutex_unlock(&MappingsLock);

  Mapping mapping;
  mapping.base = base;
  mapping.size = size;

  try {
    mapping.pageset = PagesetRef::createPhysical(systemHandle(), base, size);
    mapping.vmar = VmarRef::reserve(kCurrentAddressSpace, size);

    // Uncacheable, because a register window is the reason most of these exist and a write-back
    // mapping of one lets the processor merge or hold accesses the device does not expect. The
    // tables are read once each through the same path and lose nothing by it.
    auto address = mapping.vmar.map(mapping.pageset, size, MemoryPermissions::kReadWrite,
                                    MemoryCache::kStrongUncacheable, 0, mapping.vmar.start());
    mapping.address = reinterpret_cast<uint8_t *>(address);
  } catch (const std::exception &error) {
    logError("Cannot reach physical %llx: %s", static_cast<unsigned long long>(base), error.what());

    return nullptr;
  }

  auto address = mapping.address + (where - base);

  pthread_mutex_lock(&MappingsLock);
  Mappings.push_back(std::move(mapping));
  pthread_mutex_unlock(&MappingsLock);

  return address;
}

// What ACPICA counts units of an event in, which is a semaphore however it is named:
// ACPI_MUTEX_TYPE leaves a mutex as one of these too. A pthread condition variable rather than
// anything of this system's own, because ACPICA blocks in it and the executor this service runs is
// not somewhere to block.
struct Semaphore {
  pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t available = PTHREAD_COND_INITIALIZER;
  uint32_t units;
  uint32_t maximum;
};

// Work AcpiOsExecute was handed, run by runDeferredWork rather than on a thread of its own.
//
// ACPICA hands over global event and notify work this way and expects it to happen later; what it
// does not expect is for it to happen inside the call, where the caller is holding the interpreter
// and the callback wants it. Deferring costs nothing while the service is single threaded and
// everything it does happens in one operation.
struct DeferredCall {
  ACPI_OSD_EXEC_CALLBACK function;
  void *context;
};

std::deque<DeferredCall> Deferred;
pthread_mutex_t DeferredLock = PTHREAD_MUTEX_INITIALIZER;

// The handler ACPICA installed for the system control interrupt, and the line it asked for.
// Recorded rather than wired up: nothing delivers to it until the service has a thread waiting on
// the interrupt object.
ACPI_OSD_HANDLER InterruptHandler;
void *InterruptContext;
uint32_t InterruptNumber;

// How many times around a pause loop makes a microsecond, measured once against the monotonic
// clock. AcpiOsStall promises a busy wait of a few microseconds and reading the clock per
// iteration would cost more than the wait.
uint64_t PausesInOneMicrosecond;

uint64_t monotonicMicroseconds() {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  if (clockGet(kSystemCallClockMonotonic, &seconds, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return (seconds * 1000000) + (nanoseconds / 1000);
}

void calibrateStall() {
  constexpr uint64_t kPasses = 200000;

  auto start = monotonicMicroseconds();
  for (uint64_t i = 0; i < kPasses; ++i) {
    asm volatile("pause" ::: "memory");
  }

  auto elapsed = monotonicMicroseconds() - start;

  // A clock that did not move, or moved so little that the division would answer zero, leaves the
  // loop running once per microsecond asked for. That is a stall that is too short rather than one
  // that hangs, which is the safer way to be wrong about a delay ACPI asks for.
  PausesInOneMicrosecond = elapsed ? std::max<uint64_t>(kPasses / elapsed, 1) : 1;
}
} // namespace

namespace desktop::acpi {
void setRootPointer(uint64_t address) { RootPointer = address; }

void runDeferredWork() {
  for (;;) {
    DeferredCall call;

    pthread_mutex_lock(&DeferredLock);
    if (Deferred.empty()) {
      pthread_mutex_unlock(&DeferredLock);

      return;
    }

    call = Deferred.front();
    Deferred.pop_front();
    pthread_mutex_unlock(&DeferredLock);

    call.function(call.context);
  }
}
} // namespace desktop::acpi

void *AcpiOsAllocate(ACPI_SIZE Size) { return malloc(Size); }

void AcpiOsFree(void *Memory) { free(Memory); }

ACPI_STATUS
AcpiOsInitialize(void) {
  calibrateStall();

  return AE_OK;
}

ACPI_STATUS
AcpiOsTerminate(void) { return AE_OK; }

ACPI_PHYSICAL_ADDRESS
AcpiOsGetRootPointer(void) {
  // Not AcpiFindRootPointer: that reads the BIOS data area and scans the read-only region below a
  // megabyte, neither of which this process can reach and neither of which UEFI firmware is obliged
  // to have left a copy in. The address came from the kernel with the device.
  return RootPointer;
}

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length) {
  return mapPhysical(Where, Length);
}

// Nothing, deliberately. What mapPhysical built is kept; the reasoning is there.
void AcpiOsUnmapMemory(void *LogicalAddress, ACPI_SIZE Size) {}

ACPI_STATUS
AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 *Value, UINT32 Width) {
  *Value = 0;

  auto memory = mapPhysical(Address, Width / 8);
  if (!memory) {
    return AE_NO_MEMORY;
  }

  switch (Width) {
  case 64:
    *Value = *reinterpret_cast<volatile uint64_t *>(memory);
    break;

  case 32:
    *Value = *reinterpret_cast<volatile uint32_t *>(memory);
    break;

  case 16:
    *Value = *reinterpret_cast<volatile uint16_t *>(memory);
    break;

  case 8:
    *Value = *reinterpret_cast<volatile uint8_t *>(memory);
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 Value, UINT32 Width) {
  auto memory = mapPhysical(Address, Width / 8);
  if (!memory) {
    return AE_NO_MEMORY;
  }

  switch (Width) {
  case 64:
    *reinterpret_cast<volatile uint64_t *>(memory) = Value;
    break;

  case 32:
    *reinterpret_cast<volatile uint32_t *>(memory) = static_cast<uint32_t>(Value);
    break;

  case 16:
    *reinterpret_cast<volatile uint16_t *>(memory) = static_cast<uint16_t>(Value);
    break;

  case 8:
    *reinterpret_cast<volatile uint8_t *>(memory) = static_cast<uint8_t>(Value);
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsReadPort(ACPI_IO_ADDRESS Address, UINT32 *Value, UINT32 Width) {
  *Value = 0;

  switch (Width) {
  case 32:
    *Value = readPort32(static_cast<uint16_t>(Address));
    break;

  case 16:
    *Value = readPort16(static_cast<uint16_t>(Address));
    break;

  case 8:
    *Value = readPort8(static_cast<uint16_t>(Address));
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsWritePort(ACPI_IO_ADDRESS Address, UINT32 Value, UINT32 Width) {
  switch (Width) {
  case 32:
    writePort32(static_cast<uint16_t>(Address), Value);
    break;

  case 16:
    writePort16(static_cast<uint16_t>(Address), static_cast<uint16_t>(Value));
    break;

  case 8:
    writePort8(static_cast<uint16_t>(Address), static_cast<uint8_t>(Value));
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

// Configuration space, memory mapped, from the window the MCFG describes for the segment.
//
// Not the 0xcf8/0xcfc pair the kernel's layer used. That is an address register and a data register
// written one after the other, and this process is not the only one reaching configuration space --
// PciBus is, through the same window this uses. Two processes interleaving a pair of port writes
// would each read the other's register; ECAM is one access with the whole address in it.
//
// Null for a function on a segment the MCFG did not describe, which answers AE_NOT_IMPLEMENTED. An
// AML region that cannot be reached is better than one reached through a racing pair of ports.
volatile uint8_t *configurationSpace(const ACPI_PCI_ID *id) {
  auto window = desktop::acpi::configurationWindow(id->Segment, static_cast<uint8_t>(id->Bus));
  if (!window) {
    return nullptr;
  }

  // Four kilobytes per function, eight functions per device, thirty-two devices per bus.
  auto offset =
      (uint64_t{id->Bus} << 20) | (uint64_t{id->Device} << 15) | (uint64_t{id->Function} << 12);

  return mapPhysical(window + offset, kPageSize);
}

ACPI_STATUS
AcpiOsReadPciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 *Value, UINT32 Width) {
  *Value = 0;

  auto space = configurationSpace(PciId);
  if (!space) {
    return AE_NOT_IMPLEMENTED;
  }

  switch (Width) {
  case 64:
    *Value = *reinterpret_cast<volatile uint32_t *>(space + Reg) |
             (uint64_t{*reinterpret_cast<volatile uint32_t *>(space + Reg + 4)} << 32);
    break;

  case 32:
    *Value = *reinterpret_cast<volatile uint32_t *>(space + Reg);
    break;

  case 16:
    *Value = *reinterpret_cast<volatile uint16_t *>(space + Reg);
    break;

  case 8:
    *Value = *(space + Reg);
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsWritePciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 Value, UINT32 Width) {
  auto space = configurationSpace(PciId);
  if (!space) {
    return AE_NOT_IMPLEMENTED;
  }

  switch (Width) {
  case 64:
    *reinterpret_cast<volatile uint32_t *>(space + Reg) = static_cast<uint32_t>(Value);
    *reinterpret_cast<volatile uint32_t *>(space + Reg + 4) = static_cast<uint32_t>(Value >> 32);
    break;

  case 32:
    *reinterpret_cast<volatile uint32_t *>(space + Reg) = static_cast<uint32_t>(Value);
    break;

  case 16:
    *reinterpret_cast<volatile uint16_t *>(space + Reg) = static_cast<uint16_t>(Value);
    break;

  case 8:
    *(space + Reg) = static_cast<uint8_t>(Value);
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

// A pthread mutex rather than anything that raises a protection level: there is no such thing here,
// and what these guard is ACPICA's own state rather than anything an interrupt reaches. The flags
// the kernel's layer carried the saved level in have nothing to carry and are zero.
ACPI_STATUS
AcpiOsCreateLock(ACPI_SPINLOCK *OutHandle) {
  auto lock = new (std::nothrow) pthread_mutex_t(PTHREAD_MUTEX_INITIALIZER);
  if (!lock) {
    return AE_NO_MEMORY;
  }

  *OutHandle = lock;
  return AE_OK;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK Handle) { delete reinterpret_cast<pthread_mutex_t *>(Handle); }

ACPI_CPU_FLAGS
AcpiOsAcquireLock(ACPI_SPINLOCK Handle) {
  pthread_mutex_lock(reinterpret_cast<pthread_mutex_t *>(Handle));

  return 0;
}

void AcpiOsReleaseLock(ACPI_SPINLOCK Handle, ACPI_CPU_FLAGS Flags) {
  pthread_mutex_unlock(reinterpret_cast<pthread_mutex_t *>(Handle));
}

ACPI_STATUS
AcpiOsCreateSemaphore(UINT32 MaxUnits, UINT32 InitialUnits, ACPI_SEMAPHORE *OutHandle) {
  auto semaphore = new (std::nothrow) Semaphore();
  if (!semaphore) {
    return AE_NO_MEMORY;
  }

  semaphore->units = InitialUnits;
  semaphore->maximum = MaxUnits;
  *OutHandle = semaphore;

  return AE_OK;
}

// A null handle is ACPICA asking about a semaphore it never got: the object holding one is zeroed
// when it is created, and the cleanup path after a failed AcpiOsCreateSemaphore deletes it
// regardless. AE_BAD_PARAMETER is what its own layers answer and what it expects; dereferencing it
// faults instead.
ACPI_STATUS
AcpiOsDeleteSemaphore(ACPI_SEMAPHORE Handle) {
  if (!Handle) {
    return AE_BAD_PARAMETER;
  }

  delete reinterpret_cast<Semaphore *>(Handle);
  return AE_OK;
}

ACPI_STATUS
AcpiOsWaitSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units, UINT16 Timeout) {
  if (!Handle) {
    return AE_BAD_PARAMETER;
  }

  auto semaphore = reinterpret_cast<Semaphore *>(Handle);
  auto status = AE_OK;

  pthread_mutex_lock(&semaphore->lock);
  while (semaphore->units < Units) {
    if (Timeout == 0) {
      status = AE_TIME;
      break;
    }

    if (Timeout == ACPI_WAIT_FOREVER) {
      pthread_cond_wait(&semaphore->available, &semaphore->lock);
      continue;
    }

    struct timespec deadline = {};
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += Timeout / 1000;
    deadline.tv_nsec += (Timeout % 1000) * 1000000;
    if (deadline.tv_nsec >= 1000000000) {
      deadline.tv_sec += 1;
      deadline.tv_nsec -= 1000000000;
    }

    if (pthread_cond_timedwait(&semaphore->available, &semaphore->lock, &deadline) != 0) {
      status = AE_TIME;
      break;
    }
  }

  if (status == AE_OK) {
    semaphore->units -= Units;
  }
  pthread_mutex_unlock(&semaphore->lock);

  return status;
}

ACPI_STATUS
AcpiOsSignalSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units) {
  if (!Handle) {
    return AE_BAD_PARAMETER;
  }

  auto semaphore = reinterpret_cast<Semaphore *>(Handle);

  pthread_mutex_lock(&semaphore->lock);
  semaphore->units += Units;
  pthread_cond_broadcast(&semaphore->available);
  pthread_mutex_unlock(&semaphore->lock);

  return AE_OK;
}

ACPI_THREAD_ID
AcpiOsGetThreadId(void) {
  // ACPICA treats zero as no thread at all and asserts on one, so a thread whose identifier happens
  // to be zero has to be called something else.
  auto id = reinterpret_cast<uintptr_t>(pthread_self());

  return id ? id : 1;
}

ACPI_STATUS
AcpiOsExecute(ACPI_EXECUTE_TYPE Type, ACPI_OSD_EXEC_CALLBACK Function, void *Context) {
  if (!Function) {
    return AE_BAD_PARAMETER;
  }

  pthread_mutex_lock(&DeferredLock);
  Deferred.push_back({.function = Function, .context = Context});
  pthread_mutex_unlock(&DeferredLock);

  return AE_OK;
}

void AcpiOsWaitEventsComplete(void) { desktop::acpi::runDeferredWork(); }

void AcpiOsSleep(UINT64 Milliseconds) {
  struct timespec requested = {.tv_sec = static_cast<time_t>(Milliseconds / 1000),
                               .tv_nsec = static_cast<long>((Milliseconds % 1000) * 1000000)};

  nanosleep(&requested, nullptr);
}

void AcpiOsStall(UINT32 Microseconds) {
  auto passes = PausesInOneMicrosecond * Microseconds;
  for (uint64_t i = 0; i < passes; ++i) {
    asm volatile("pause" ::: "memory");
  }
}

// In hundred-nanosecond units, which is what ACPICA's timeouts are counted in. A wrong scale here
// shows up nowhere except as timeouts that are out by a factor of ten or of ten thousand.
UINT64
AcpiOsGetTimer(void) {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  if (clockGet(kSystemCallClockMonotonic, &seconds, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return (seconds * 10000000) + (nanoseconds / 100);
}

ACPI_STATUS
AcpiOsInstallInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine,
                              void *Context) {
  if (!ServiceRoutine) {
    return AE_BAD_PARAMETER;
  }

  if (InterruptHandler) {
    return AE_ALREADY_EXISTS;
  }

  InterruptHandler = ServiceRoutine;
  InterruptContext = Context;
  ::InterruptNumber = InterruptNumber;

  // Recorded, not wired up. Delivering to it takes a thread waiting on the interrupt object the
  // Device Manager minted, which this service does not have yet -- so the firmware's own events are
  // accepted and never arrive.
  logInfo("ACPI would take its events on interrupt %u through %p, which nothing delivers yet",
          ::InterruptNumber, InterruptContext);

  return AE_OK;
}

ACPI_STATUS
AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine) {
  if (InterruptHandler != ServiceRoutine) {
    return AE_NOT_EXIST;
  }

  InterruptHandler = nullptr;
  InterruptContext = nullptr;
  ::InterruptNumber = 0;

  return AE_OK;
}

ACPI_STATUS
AcpiOsTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_TABLE_HEADER **NewTable) {
  *NewTable = nullptr;
  return AE_OK;
}

ACPI_STATUS
AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_PHYSICAL_ADDRESS *NewAddress,
                            UINT32 *NewTableLength) {
  *NewAddress = 0;
  *NewTableLength = 0;
  return AE_OK;
}

ACPI_STATUS
AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *InitVal, ACPI_STRING *NewVal) {
  *NewVal = nullptr;
  return AE_OK;
}

// Last chance to act before the PM1 control registers are written, once the values are known.
// Nothing here needs it; returning AE_CTRL_TERMINATE would abort the sleep instead.
ACPI_STATUS
AcpiOsEnterSleep(UINT8 SleepState, UINT32 RegaValue, UINT32 RegbValue) { return AE_OK; }

// ACPICA writes a line in several calls and puts its own newlines in, so its output is buffered
// here and given to the log a line at a time rather than a call at a time. A fragment longer than
// the buffer is flushed as it stands: a diagnostic that was split is still a diagnostic.
void AcpiOsVprintf(const char *Format, std::va_list Args) {
  static char line[512];
  static size_t used;

  char fragment[512];
  auto length = vsnprintf(fragment, sizeof(fragment), Format, Args);
  if (length <= 0) {
    return;
  }

  for (size_t i = 0; (i < static_cast<size_t>(length)) && fragment[i]; ++i) {
    if ((fragment[i] == '\n') || (used == sizeof(line) - 1)) {
      line[used] = 0;
      if (used) {
        logInfo("%s", line);
      }

      used = 0;
      if (fragment[i] == '\n') {
        continue;
      }
    }

    line[used++] = fragment[i];
  }
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *Format, ...) {
  std::va_list args;
  va_start(args, Format);
  AcpiOsVprintf(Format, args);
  va_end(args);
}

ACPI_STATUS
AcpiOsSignal(UINT32 Function, void *Info) {
  switch (Function) {
  case ACPI_SIGNAL_FATAL: {
    // The kernel's layer panicked here, which it could: it was the kernel. This is a service, and
    // what a fatal AML error costs is this service rather than the machine.
    auto info = reinterpret_cast<ACPI_SIGNAL_FATAL_INFO *>(Info);
    logError("Fatal AML error of type %x, code %x, argument %x", info->Type, info->Code,
             info->Argument);
    exit(1);
  }

  case ACPI_SIGNAL_BREAKPOINT:
    logInfo("AML breakpoint '%s'", static_cast<const char *>(Info));
    break;

  default:
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}
