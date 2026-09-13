/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI OS services layer
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <algorithm>
#include <arch/descriptor.h>
#include <arch/port.h>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <kernel/acpi.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/process.h>
#include <kernel/semaphore.h>

// ACPICA declares these in acpi.h, at global scope and with C linkage, so they cannot be defined
// inside desktop::kernel the way the rest of the kernel is.
using namespace desktop;
using namespace desktop::kernel;

namespace {
// ACPICA reads and writes single registers by physical address, and did so by reserving a page of
// kernel address space, touching it and giving it back -- a search and a shootdown for every access
// to one register.
//
// Where the address is memory, the direct map already reaches it, and that is most of them: the
// tables, and the registers ACPI describes in memory space, are RAM. Only what is not falls back to
// a mapping. The cache attribute is the same either way, because mapIoSpace defaulted to write-back
// here, which is what the direct map is.
void *mapRegister(ACPI_PHYSICAL_ADDRESS address, UINT32 width, MemoryPermissions permissions) {
  return isPhysicalMemory(address) ? physicalAddressToVirtual(address)
                                   : mapIoSpace(address, width / 8, permissions);
}

void unmapRegister(ACPI_PHYSICAL_ADDRESS address, void *memory) {
  if (!isPhysicalMemory(address)) {
    unmapIoSpace(memory);
  }
}
} // namespace

ACPI_CPU_FLAGS
AcpiOsAcquireLock(ACPI_SPINLOCK Handle) {
  // The flags ACPICA carries from here to AcpiOsReleaseLock are what the interrupt protection level
  // travels in. It belongs to the acquisition rather than to the lock, and this is the only place
  // to put it that ACPICA gives back at release.
  return static_cast<ACPI_CPU_FLAGS>(reinterpret_cast<Spinlock *>(Handle)->acquire());
}

void *AcpiOsAllocate(ACPI_SIZE Size) { return malloc(Size); }

ACPI_STATUS
AcpiOsCreateLock(ACPI_SPINLOCK *OutHandle) {
  try {
    *OutHandle = new Spinlock(Irql::kHigh);
  } catch (OutOfMemoryException) {
    return AE_NO_MEMORY;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsCreateSemaphore(UINT32 MaxUnits, UINT32 InitialUnits, ACPI_SEMAPHORE *OutHandle) {
  // ACPICA counts units in a UINT32 and asks for ACPI_NO_UNIT_LIMIT -- every bit set -- for the
  // semaphore behind an event. A Semaphore counts in an int and rejects a maximum that is not
  // positive, so the request has to be clamped rather than converted: INT_MAX is what the kernel's
  // own unbounded signal already means by no limit, and no ACPI object approaches either bound.
  constexpr UINT32 kUnitLimit = INT_MAX;

  try {
    *OutHandle = Semaphore::create(static_cast<int>(std::min(InitialUnits, kUnitLimit)),
                                   static_cast<int>(std::min(MaxUnits, kUnitLimit)))
                     .detach();
  } catch (InvalidParameterException) {
    return AE_BAD_PARAMETER;
  } catch (OutOfMemoryException) {
    return AE_NO_MEMORY;
  }

  return AE_OK;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK Handle) { delete reinterpret_cast<Spinlock *>(Handle); }

// A null handle is ACPICA asking about a semaphore it never got: the object holding one is zeroed
// when it is created, and the cleanup path that follows a failed AcpiOsCreateSemaphore deletes it
// regardless. Answering AE_BAD_PARAMETER is what every one of ACPICA's own OS layers does, and what
// it expects here; dereferencing it faults instead. The same holds of signalling and waiting, and
// of a mutex, which is a semaphore under ACPI_MUTEX_TYPE's default.
ACPI_STATUS
AcpiOsDeleteSemaphore(ACPI_SEMAPHORE Handle) {
  if (!Handle) {
    return AE_BAD_PARAMETER;
  }

  reinterpret_cast<Semaphore *>(Handle)->close();
  return AE_OK;
}

// Last chance to act before the PM1 control registers are written, once the
// values are known. Nothing here needs it; returning AE_CTRL_TERMINATE would
// abort the sleep instead.
ACPI_STATUS
AcpiOsEnterSleep(UINT8 SleepState, UINT32 RegaValue, UINT32 RegbValue) { return AE_OK; }

ACPI_STATUS
AcpiOsExecute(ACPI_EXECUTE_TYPE Type, ACPI_OSD_EXEC_CALLBACK Function, void *Context) {
  if (!Function) {
    return AE_BAD_PARAMETER;
  }

  try {
    Thread::create(reinterpret_cast<ThreadFunction>(Function), Context)->start();
  } catch (OutOfMemoryException) {
    return AE_NO_MEMORY;
  }

  return AE_OK;
}

void AcpiOsFree(void *Memory) { free(Memory); }

ACPI_PHYSICAL_ADDRESS
AcpiOsGetRootPointer(void) {
  // Not AcpiFindRootPointer: that reads the BIOS data area and scans the read-only region below a
  // megabyte, and UEFI firmware is not obliged to have left a copy of the pointer in either. The
  // firmware published it in its configuration table and the boot loader carried it across.
  return desktop::kernel::boot::acpiRootPointer();
}

ACPI_THREAD_ID
AcpiOsGetThreadId(void) { return Thread::current()->getId(); }

UINT64
AcpiOsGetTimer(void) { return getMonotonicTicks() * 10; }

ACPI_STATUS
AcpiOsInitialize(void) { return AE_OK; }

ACPI_STATUS
AcpiOsInstallInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine,
                              void *Context) {
  DbgPrintf("ACPI installing interrupt handler %u", InterruptNumber);
  installInterruptHandler(InterruptNumber, reinterpret_cast<IsrFunction>(ServiceRoutine), Context);

  return AE_OK;
}

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length) {
  try {
    return mapIoSpace(Where, Length, MemoryPermissions::kReadWrite);
  } catch (OutOfMemoryException) {
    return nullptr;
  }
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

// Where everything ACPICA has to say goes: AcpiError and AcpiWarning report through here, and so
// does every namespace and resource trace. Through debugWrite rather than DbgPrintf because ACPICA
// writes a line in several calls and puts its own newlines in, so a filename and a line number per
// call would break each of its lines into several of ours.
//
// A fragment longer than the buffer is truncated rather than split. ACPICA's longest single call is
// a table header, well inside this, and a diagnostic that loses its tail is still a diagnostic --
// where one that is not printed at all is a namespace walk debugging blind.
void AcpiOsVprintf(const char *Format, std::va_list Args) {
  char buffer[256];
  auto length = vsnprintf(buffer, sizeof(buffer), Format, Args);
  if (length <= 0) {
    return;
  }

  debugWrite(buffer, std::min(static_cast<size_t>(length), sizeof(buffer) - 1));
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *Format, ...) {
  std::va_list args;
  va_start(args, Format);
  AcpiOsVprintf(Format, args);
  va_end(args);
}

ACPI_STATUS
AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 *Value, UINT32 Width) {
  *Value = 0;

  try {
    auto memory = mapRegister(Address, Width, MemoryPermissions::kRead);

    switch (Width) {
    case 64:
      *Value = *reinterpret_cast<uint64_t *>(memory);
      break;

    case 32:
      *Value = *reinterpret_cast<uint32_t *>(memory);
      break;

    case 16:
      *Value = *reinterpret_cast<uint16_t *>(memory);
      break;

    case 8:
      *Value = *reinterpret_cast<uint8_t *>(memory);
      break;

    default:
      assert(false);
      return AE_BAD_PARAMETER;
    }

    unmapRegister(Address, memory);
  } catch (OutOfMemoryException) {
    return AE_NO_MEMORY;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsReadPciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 *Value, UINT32 Width) {
  *Value = 0;

  if (PciId->Segment) {
    assert(false);
  }

  for (int i = 0; i <= Width / 64; ++i) {
    uint32_t address = 0x80000000 | (PciId->Bus << 16) | (PciId->Device << 11) |
                       (PciId->Function << 8) | (Reg & 0xfc);

    uint64_t value;
    writePort32(0xcf8, address);
    value = readPort32(0xcfc);

    uint32_t mask;
    switch (Width) {
    case 64:
    case 32:
      mask = 0xffffffff;
      break;

    case 16:
      mask = 0xffff;
      break;

    case 8:
      mask = 0xff;
      break;

    default:
      assert(false);
      return AE_BAD_PARAMETER;
    }

    *Value |= ((value >> ((Reg & 2) * 8)) & mask) << (i * 32);
    Reg += 8;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsReadPort(ACPI_IO_ADDRESS Address, UINT32 *Value, UINT32 Width) {
  *Value = 0;

  switch (Width) {
  case 32:
    *Value = readPort32(Address);
    break;

  case 16:
    *Value = readPort16(Address);
    break;

  case 8:
    *Value = readPort8(Address);
    break;

  default:
    assert(false);
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

void AcpiOsReleaseLock(ACPI_SPINLOCK Handle, ACPI_CPU_FLAGS Flags) {
  reinterpret_cast<Spinlock *>(Handle)->release(static_cast<Irql>(Flags));
}

ACPI_STATUS
AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine) {
  throw NotImplementedException();
}

ACPI_STATUS
AcpiOsSignal(UINT32 Function, void *Info) {
  switch (Function) {
  case ACPI_SIGNAL_FATAL: {
    auto info = reinterpret_cast<ACPI_SIGNAL_FATAL_INFO *>(Info);
    DbgPrintf("AML fatal error of type %x, code %x, argument %x", info->Type, info->Code,
              info->Argument);
    panic("Fatal AML error");
  }

  case ACPI_SIGNAL_BREAKPOINT:
    DbgPrintf("AML breakpoint '%s'", static_cast<const char *>(Info));
    breakpoint();
    break;

  default:
    assert(false);
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsSignalSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units) {
  if (!Handle) {
    return AE_BAD_PARAMETER;
  }

  try {
    auto semaphore = reinterpret_cast<Semaphore *>(Handle);
    semaphore->release(Units);
  } catch (InvalidParameterException) {
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

void AcpiOsSleep(UINT64 Milliseconds) { sleep(Milliseconds * 1000); }

void AcpiOsStall(UINT32 Microseconds) { stall(Microseconds); }

ACPI_STATUS
AcpiOsTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_TABLE_HEADER **NewTable) {
  *NewTable = nullptr;
  return AE_OK;
}

ACPI_STATUS
AcpiOsTerminate(void) { return AE_OK; }

void AcpiOsUnmapMemory(void *LogicalAddress, ACPI_SIZE Size) { unmapIoSpace(LogicalAddress); }

void AcpiOsWaitEventsComplete(void) {}

ACPI_STATUS
AcpiOsWaitSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units, UINT16 Timeout) {
  if (!Handle) {
    return AE_BAD_PARAMETER;
  }

  try {
    auto semaphore = reinterpret_cast<Semaphore *>(Handle);
    if (Timeout == ACPI_WAIT_FOREVER) {
      semaphore->wait();
    } else {
      semaphore->wait(static_cast<uint64_t>(Timeout) * 1000);
    }
  } catch (InvalidParameterException) {
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 Value, UINT32 Width) {
  try {
    auto memory = mapRegister(Address, Width, MemoryPermissions::kReadWrite);

    switch (Width) {
    case 64:
      *reinterpret_cast<uint64_t *>(memory) = Value;
      break;

    case 32:
      *reinterpret_cast<uint32_t *>(memory) = Value & 0xffffffff;
      break;

    case 16:
      *reinterpret_cast<uint16_t *>(memory) = Value & 0xffff;
      break;

    case 8:
      *reinterpret_cast<uint8_t *>(memory) = Value & 0xff;
      break;

    default:
      assert(false);
      return AE_BAD_PARAMETER;
    }

    unmapRegister(Address, memory);
  } catch (OutOfMemoryException) {
    return AE_NO_MEMORY;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsWritePciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 Value, UINT32 Width) {
  if (PciId->Segment) {
    assert(false);
  }

  for (int i = 0; i <= Width / 64; ++i) {
    uint32_t address = 0x80000000 | (PciId->Bus << 16) | (PciId->Device << 11) |
                       (PciId->Function << 8) | (Reg & 0xfc);

    uint32_t mask;
    switch (Width) {
    case 64:
    case 32:
      mask = 0xffffffff;
      break;

    case 16:
      mask = 0xffff;
      break;

    case 8:
      mask = 0xff;
      break;

    default:
      assert(false);
      return AE_BAD_PARAMETER;
    }

    writePort32(0xcf8, address);
    auto value = readPort32(0xcfc);
    writePort32(0xcf8, address);
    mask <<= (Reg & 2) * 8;
    value &= ~mask;
    value |= static_cast<uint32_t>(Value) & mask;
    writePort32(0xcfc, value);

    Reg += 8;
    Value >>= 32;
  }

  return AE_OK;
}

ACPI_STATUS
AcpiOsWritePort(ACPI_IO_ADDRESS Address, UINT32 Value, UINT32 Width) {
  switch (Width) {
  case 32:
    writePort32(Address, Value);
    break;

  case 16:
    writePort16(Address, static_cast<uint16_t>(Value));
    break;

  case 8:
    writePort8(Address, static_cast<uint8_t>(Value));
    break;

  default:
    assert(false);
    return AE_BAD_PARAMETER;
  }

  return AE_OK;
}
