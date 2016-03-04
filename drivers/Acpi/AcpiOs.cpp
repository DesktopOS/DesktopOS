/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   AcpiOs interop layer
*   Muon Core Driver
**********************************************************/
#include <cstdlib>
#include <muon/io.h>
#include <muon/memory.h>
#include <muon/process.h>
#include <muon/sync.h>
#include "platform/acenv.h"
#include "actypes.h"
#include "acexcep.h"
#include "acrestyp.h"
#include "acpixf.h"
#include "acpiosxf.h"
using namespace Kernel;


ACPI_STATUS AcpiOsInitialize()
{
    return AE_OK;
}

ACPI_STATUS AcpiOsTerminate()
{
    return AE_OK;
}

ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer()
{
    ACPI_SIZE ret;
    AcpiFindRootPointer(&ret);
    return ret;
}

ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES* PredefinedObject,
                                                ACPI_STRING* NewValue)
{
    *NewValue = nullptr;
    return AE_OK;
}

ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER* ExistingTable,
                                           ACPI_TABLE_HEADER** NewTable)
{
    *NewTable = nullptr;
    return AE_OK;
}

ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER* ExistingTable,
                                                   ACPI_PHYSICAL_ADDRESS* NewAddress,
                                                   UINT32* NewTableLength)
{
    *NewAddress = 0;
    *NewTableLength = 0;
    return AE_OK;
}

void* AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS PhysicalAddress, ACPI_SIZE Length)
{
    return Memory::MapPhysical(reinterpret_cast<void*>(PhysicalAddress), Length);
}

void AcpiOsUnmapMemory(void* where, ACPI_SIZE length)
{
    return Memory::UnmapPhysical(where, length);
}

ACPI_STATUS AcpiOsGetPhysicalAddress(void* LogicalAddress,
                                                ACPI_PHYSICAL_ADDRESS* PhysicalAddress)
{
    *PhysicalAddress = reinterpret_cast<ACPI_PHYSICAL_ADDRESS>(
                                                        Memory::VirtualToPhysical(LogicalAddress));
    return AE_OK;
}

void* AcpiOsAllocate(ACPI_SIZE Size)
{
    return malloc(Size);
}

void AcpiOsFree(void* Memory)
{
    free(Memory);
}

ACPI_THREAD_ID AcpiOsGetThreadId()
{
    return reinterpret_cast<ACPI_THREAD_ID>(ProcessManager::CurrentThread);
}

ACPI_STATUS AcpiOsInstallInterruptHandler(UINT32 InterruptLevel,
                                                     ACPI_OSD_HANDLER Handler,
                                                     void* Context)
{
    Interrupts::Register(InterruptLevel, reinterpret_cast<ThreadFunction>(Handler), Context);
    return AE_OK;
}

ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber,
                                                    ACPI_OSD_HANDLER Handler)
{
    throw NotImplementedException();
    return AE_OK;
}

ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS Address,
                                        UINT64* Value,
                                        UINT32 Width)
{
    void* address = Memory::MapPhysical(reinterpret_cast<void*>(Address));

    switch (Width)
    {
    case 8:
        {
            auto memory = reinterpret_cast<unsigned char*>(address);
            *Value = *memory;
            break;
        }
    case 16:
        {
            auto memory = reinterpret_cast<unsigned short*>(address);
            *Value = *memory;
            break;
        }
    case 32:
        {
            auto memory = reinterpret_cast<unsigned*>(address);
            *Value = *memory;
            break;
        }
    default:
        throw InvalidParameterException();
    }

    Memory::UnmapPhysical(address);
    return AE_OK;
}

ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS Address,
                                         UINT64 Value,  
                                         UINT32 Width)
{
    void* address = Memory::MapPhysical(reinterpret_cast<void*>(Address));

    switch (Width)
    {
    case 8:
        {
            auto memory = reinterpret_cast<unsigned char*>(address);
            *memory = Value;
            break;
        }
    case 16:
        {
            auto memory = reinterpret_cast<unsigned short*>(address);
            *memory = Value;
            break;
        }
    case 32:
        {
            auto memory = reinterpret_cast<unsigned*>(address);
            *memory = Value;
            break;
        }
    default:
        throw InvalidParameterException();
    }

    Memory::UnmapPhysical(address);
    return AE_OK;
}

ACPI_STATUS AcpiOsCreateSemaphore(UINT32 MaxUnits,
                                             UINT32 InitialUnits,
                                             ACPI_SEMAPHORE* OutHandle)
{
    auto semaphore = Semaphore::Create("", InitialUnits);
    semaphore->Reference();
    *OutHandle = reinterpret_cast<ACPI_SEMAPHORE*>(semaphore.get());
    return AE_OK;
}

ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE Handle)
{
    auto semaphore = reinterpret_cast<Semaphore*>(Handle);
    semaphore->Close();
    return AE_OK;
}

ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units, UINT16 Timeout)
{
    if (Units > 1)
    {
        throw InvalidParameterException();
    }

    auto semaphore = reinterpret_cast<Semaphore*>(Handle);
    if (Timeout == 0xffff)
    {
        semaphore->Wait();
    }
    else
    {
        semaphore->WaitTimeout(Timeout);
    }

    return AE_OK;
}

ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units)
{
    if (Units > 1)
    {
        throw InvalidParameterException();
    }

    auto semaphore = reinterpret_cast<Semaphore*>(Handle);
    semaphore->Release();

    return AE_OK;
}

ACPI_STATUS
AcpiOsCreateMutex (
    ACPI_MUTEX              *OutHandle)
{
    auto mutex = Mutex::Create();
    mutex->Reference();
    *OutHandle = reinterpret_cast<ACPI_MUTEX*>(mutex.get());
    return AE_OK;
}

void
AcpiOsDeleteMutex (
    ACPI_MUTEX              Handle)
{
    auto mutex = reinterpret_cast<Mutex*>(Handle);
    mutex->Close();
}

ACPI_STATUS
AcpiOsAcquireMutex (
    ACPI_MUTEX              Handle,
    UINT16                  Timeout)
{
    auto mutex = reinterpret_cast<Mutex*>(Handle);
    if (Timeout == 0xffff)
    {
        mutex->Wait();
    }
    else
    {
        mutex->WaitTimeout(Timeout);
    }

    return AE_OK;
}

void
AcpiOsReleaseMutex (
    ACPI_MUTEX              Handle)
{
    auto mutex = reinterpret_cast<Mutex*>(Handle);
    mutex->Release();
}

void AcpiOsSleep(UINT64 Milliseconds)
{
    Sleep(Milliseconds);
}

void AcpiOsStall(UINT32 Microseconds)
{
    throw NotImplementedException();
}

void AcpiOsVprintf(const char* Format, va_list Args)
{
}

UINT64 AcpiOsGetTimer()
{
    throw NotImplementedException();
}

ACPI_STATUS AcpiOsSignal(UINT32 Function, void* Info)
{
    if (Function == ACPI_SIGNAL_FATAL)
    {
        Panic("ACPI fatal error");
    }

    return AE_OK;
}

ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID* PciId,
                                                  UINT32 Reg,
                                                  UINT64* Value,
                                                  UINT32 Width)
{
    DbgPrintf("bus %x, device %x, function %x, reg %x, segment %x", PciId->Bus, PciId->Device, PciId->Function, Reg, PciId->Segment);
    if (PciId->Segment)
    {
        throw InvalidParameterException();
    }

    unsigned address = 0x80000000 | (PciId->Bus << 16) | (((PciId->Device << 3) | PciId->Function) << 8) | (Reg & 0xfc);
    Port::Write32(0xcf8, address);

    switch (Width)
    {
    case 8:
        *Value = Port::Read8(0xcfc);
        break;
    case 16:
        *Value = Port::Read16(0xcfc);
        break;
    case 32:
        *Value = Port::Read32(0xcfc);
        break;
    default:
        throw InvalidParameterException();
    }

    return AE_OK;
}

ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID* PciId,
                                                   UINT32 Reg,
                                                   UINT64 Value,
                                                   UINT32 Width)
{
    DbgPrintf("Write bus %x, device %x, function %x, reg %x, segment %x", PciId->Bus, PciId->Device, PciId->Function, Reg, PciId->Segment);
    if (PciId->Segment)
    {
        throw InvalidParameterException();
    }

    unsigned address = 0x80000000 | (PciId->Bus << 16) | (((PciId->Device << 3) | PciId->Function) << 8) | (Reg & 0xfc);
    Port::Write32(0xcf8, address);

    switch (Width)
    {
    case 8:
        Port::Write8(0xcfc, Value);
        break;
    case 16:
        Port::Write16(0xcfc, Value);
        break;
    case 32:
        Port::Write32(0xcfc, Value);
        break;
    default:
        throw InvalidParameterException();
    }

    return AE_OK;
}

ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS Address, UINT32* Value, UINT32 Width)
{
    switch (Width)
    {
    case 8:
        *Value = Port::Read8(Address);
        break;
    case 16:
        *Value = Port::Read16(Address);
        break;
    case 32:
        *Value = Port::Read32(Address);
        break;
    default:
        throw InvalidParameterException();
    }

    return AE_OK;
}

ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS Address, UINT32 Value, UINT32 Width)
{
    switch (Width)
    {
    case 8:
        Port::Write8(Address, Value);
        break;
    case 16:
        Port::Write16(Address, Value);
        break;
    case 32:
        Port::Write32(Address, Value);
        break;
    default:
        throw InvalidParameterException();
    }

    return AE_OK;
}

void AcpiOsWaitEventsComplete()
{
}

ACPI_STATUS AcpiOsExecute(ACPI_EXECUTE_TYPE Type, 
                                     ACPI_OSD_EXEC_CALLBACK Function,
                                     void* Context)
{
    throw NotImplementedException();
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char* Format, ...)
{
}

ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK* OutHandle)
{
    return AE_OK;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK Handle)
{
}

ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK Handle)
{
    Interrupts::Disable();
    return 0;
}

void AcpiOsReleaseLock(ACPI_SPINLOCK Handle, ACPI_CPU_FLAGS Flags)
{
    Interrupts::Enable();
}