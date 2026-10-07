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
#include <limits>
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

// Physical memory ACPICA has asked for, mapped once and kept.
//
// There is no direct map in user space, so every access needs a pageset and a mapping, and ACPICA
// accesses single registers by physical address, one call each. Keeping mappings avoids two system
// calls per register access.
//
// Nothing is unmapped. ACPI describes a bounded set of tables and register windows, and holding a
// few dozen pages for the life of the service is cheaper than tracking when each is last used.
struct Mapping {
  uint64_t base;
  size_t size;
  Vmar vmar;
  Pageset pageset;
  uint8_t *address;
};

std::vector<Mapping> Mappings;
pthread_mutex_t MappingsLock = PTHREAD_MUTEX_INITIALIZER;

// Maps the pages holding `length` bytes at `where`, or returns an existing mapping that covers
// them.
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

    // Uncached, since most of these are register windows, and a write-back mapping lets the
    // processor merge or delay accesses the device does not expect. Tables are read once each
    // through the same path and lose nothing.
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

// ACPICA's semaphore; ACPI_MUTEX_TYPE makes mutexes semaphores too. A pthread condition variable
// rather than a native primitive, since ACPICA blocks in it and the executor must not block.
struct Semaphore {
  pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t available = PTHREAD_COND_INITIALIZER;
  uint32_t units;
  uint32_t maximum;
};

// Pause-loop iterations per microsecond, measured once against the monotonic clock. AcpiOsStall
// busy waits for a few microseconds, and reading the clock each iteration would cost more than the
// wait.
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

  // If the clock did not move, or moved too little for the division to be nonzero, the loop runs
  // once per requested microsecond. That errs toward too short a stall rather than a hang.
  PausesInOneMicrosecond = elapsed ? std::max<uint64_t>(kPasses / elapsed, 1) : 1;
}
} // namespace

namespace desktop::acpi {
void setRootPointer(uint64_t address) { RootPointer = address; }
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
  // Not AcpiFindRootPointer, which reads the BIOS data area and scans the read-only region below 1
  // MB. This process cannot reach either, and UEFI firmware need not leave a copy there. The
  // address came from the kernel with the device.
  return RootPointer;
}

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length) {
  return mapPhysical(Where, Length);
}

// Deliberately empty: mappings are kept. See mapPhysical.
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

// Memory-mapped configuration space, from the window the MCFG describes for the segment.
//
// Not the 0xcf8/0xcfc port pair, which is an address write followed by a data access. PciBus also
// accesses configuration space, through the same window, and two processes interleaving port pairs
// would read each other's registers; ECAM is a single access.
//
// Null for a segment the MCFG does not describe, which returns AE_NOT_IMPLEMENTED; an unreachable
// AML region is better than one reached through racing port pairs.
volatile uint8_t *configurationSpace(const ACPI_PCI_ID *id) {
  if (id->Bus > std::numeric_limits<uint8_t>::max()) {
    return nullptr;
  }

  auto window = desktop::acpi::configurationWindow(id->Segment, static_cast<uint8_t>(id->Bus));
  if (!window) {
    return nullptr;
  }

  // 4 KB per function, 8 functions per device, 32 devices per bus.
  auto offset = (uint64_t{id->Device} << 15) | (uint64_t{id->Function} << 12);

  return mapPhysical(window.address + offset, kPageSize);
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

// A pthread mutex, since there are no interrupt levels to raise in user space and these locks guard
// only ACPICA's own state. The flags that would carry a saved level are zero.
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

// A null handle means ACPICA is asking about a semaphore it never got: the owning object is zeroed
// at creation, and the cleanup after a failed AcpiOsCreateSemaphore deletes it anyway.
// AE_BAD_PARAMETER is what ACPICA's own layers return and expect; dereferencing it would fault.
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
  // ACPICA treats zero as no thread and asserts on it, so a thread whose ID is zero must be given
  // another value.
  auto id = reinterpret_cast<uintptr_t>(pthread_self());

  return id ? id : 1;
}

ACPI_STATUS
AcpiOsExecute(ACPI_EXECUTE_TYPE Type, ACPI_OSD_EXEC_CALLBACK Function, void *Context) {
  if (!Function) {
    return AE_BAD_PARAMETER;
  }

  desktop::acpi::queueDeferred(Function, Context);

  return AE_OK;
}

void AcpiOsWaitEventsComplete(void) { desktop::acpi::waitForDeferredWork(); }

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

// In 100-nanosecond units, as ACPICA's timeouts are. A wrong scale would only show up as timeouts
// off by a factor of ten or ten thousand.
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

  // Recorded and installed later. The interrupt thread starts once the service is idle, since
  // bring-up runs ACPICA on one thread and there is no benefit to changing that while it walks the
  // namespace.
  desktop::acpi::recordInterruptHandler(InterruptNumber, ServiceRoutine, Context);

  return AE_OK;
}

ACPI_STATUS
AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine) {
  return desktop::acpi::forgetInterruptHandler(ServiceRoutine) ? AE_OK : AE_NOT_EXIST;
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

// Called with the values that will enter the sleep state, before ACPICA writes them. Powering off
// lets ACPICA write them. Suspending hands them to the kernel, which has to save every processor's
// state first and so must make the write itself; AE_CTRL_TERMINATE then tells ACPICA it is done.
ACPI_STATUS
AcpiOsEnterSleep(UINT8 SleepState, UINT32 RegaValue, UINT32 RegbValue) {
  if (SleepState != ACPI_STATE_S3) {
    return AE_OK;
  }

  return desktop::acpi::enterSuspend(RegaValue, RegbValue);
}

// ACPICA writes a line over several calls with its own newlines, so output is buffered and logged a
// line at a time. A fragment longer than the buffer is flushed as is.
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
    // Logged rather than panicking: in a service, a fatal AML error costs the service, not the
    // machine.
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
