/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Acpi driver
*   Muon Core Driver
**********************************************************/
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/kernel.h>
#include <muon/memory.h>
#include <muon/object.h>
#include <muon/sync.h>

extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "acpi.h"
#pragma clang diagnostic pop
}

using namespace Muon;
using namespace Muon::Kernel;


ACPI_CPU_FLAGS
AcpiOsAcquireLock (
    ACPI_SPINLOCK           Handle)
{
    reinterpret_cast<Spinlock *>(Handle)->Acquire();
    return 0;
}


void *
AcpiOsAllocate (
    ACPI_SIZE               Size)
{
    return malloc(Size);
}


ACPI_STATUS
AcpiOsCreateLock (
    ACPI_SPINLOCK           *OutHandle)
{
    try
    {
        *OutHandle = new Spinlock(Irql::High);
    }
    catch (OutOfMemoryException)
    {
        return AE_NO_MEMORY;
    }

    return AE_OK;
}


void
AcpiOsDeleteLock (
    ACPI_SPINLOCK           Handle)
{
    delete reinterpret_cast<Spinlock *>(Handle);
}


ACPI_PHYSICAL_ADDRESS
AcpiOsGetRootPointer (
    void)
{
    ACPI_PHYSICAL_ADDRESS address;
    auto status = AcpiFindRootPointer(&address);
    assert(status == AE_OK);
    return address;
}


void
AcpiOsFree (
    void *                  Memory)
{
    free(Memory);
}


ACPI_STATUS
AcpiOsInitialize (
    void)
{
    return AE_OK;
}


void *
AcpiOsMapMemory (
    ACPI_PHYSICAL_ADDRESS   Where,
    ACPI_SIZE               Length)
{
    try
    {
        return MapIoSpace(Where, Length, MemoryPermissions::ReadWrite);
    }
    catch (OutOfMemoryException)
    {
        return nullptr;
    }
}


ACPI_STATUS
AcpiOsPhysicalTableOverride (
    ACPI_TABLE_HEADER       *ExistingTable,
    ACPI_PHYSICAL_ADDRESS   *NewAddress,
    UINT32                  *NewTableLength)
{
    *NewAddress = 0;
    *NewTableLength = 0;
    return AE_OK;
}


ACPI_STATUS
AcpiOsPredefinedOverride (
    const ACPI_PREDEFINED_NAMES *InitVal,
    ACPI_STRING                 *NewVal)
{
    *NewVal = nullptr;
    return AE_OK;
}


ACPI_STATUS
AcpiOsReadMemory (
    ACPI_PHYSICAL_ADDRESS   Address,
    UINT64                  *Value,
    UINT32                  Width)
{
    *Value = 0;

    try
    {
        auto memory = MapIoSpace(Address, Width / 8, MemoryPermissions::Read);

        switch (Width)
        {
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

        UnmapIoSpace(memory, Width / 8);
    }
    catch (OutOfMemoryException)
    {
        return AE_NO_MEMORY;
    }

    return AE_OK;
}


ACPI_STATUS
AcpiOsReadPort (
    ACPI_IO_ADDRESS         Address,
    UINT32                  *Value,
    UINT32                  Width)
{
    *Value = 0;

    switch (Width)
    {
    case 32:
        *Value = ReadPort32(Address);
        break;

    case 16:
        *Value = ReadPort16(Address);
        break;

    case 8:
        *Value = ReadPort8(Address);
        break;

    default:
        assert(false);
        return AE_BAD_PARAMETER;
    }

    return AE_OK;
}


void
AcpiOsReleaseLock (
    ACPI_SPINLOCK           Handle,
    ACPI_CPU_FLAGS          Flags)
{
    reinterpret_cast<Spinlock *>(Handle)->Release();
}


ACPI_STATUS
AcpiOsRemoveInterruptHandler (
    UINT32                  InterruptNumber,
    ACPI_OSD_HANDLER        ServiceRoutine)
{
    throw NotImplementedException();
}


ACPI_STATUS
AcpiOsSignal (
    UINT32                  Function,
    void                    *Info)
{
    switch (Function)
    {
    case ACPI_SIGNAL_FATAL:
        {
            auto info = reinterpret_cast<ACPI_SIGNAL_FATAL_INFO *>(Info);
            DbgPrintf("AML fatal error of type %x, code %x, argument %x", info->Type, info->Code, info->Argument);
            Panic("Fatal AMI error");
        }

    case ACPI_SIGNAL_BREAKPOINT:
        DbgPrintf("AML breakpoint '%s'", Info);
        Breakpoint();
        break;

    default:
        assert(false);
    }

    return AE_OK;
}


ACPI_STATUS
AcpiOsTableOverride (
    ACPI_TABLE_HEADER       *ExistingTable,
    ACPI_TABLE_HEADER       **NewTable)
{
    *NewTable = nullptr;
    return AE_OK;
}


void
AcpiOsUnmapMemory (
    void                    *LogicalAddress,
    ACPI_SIZE               Size)
{
    UnmapIoSpace(LogicalAddress, Size);
}


ACPI_STATUS
AcpiOsWriteMemory (
    ACPI_PHYSICAL_ADDRESS   Address,
    UINT64                  Value,
    UINT32                  Width)
{
    try
    {
        auto memory = MapIoSpace(Address, Width / 8, MemoryPermissions::ReadWrite);

        switch (Width)
        {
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

        UnmapIoSpace(memory, Width / 8);
    }
    catch (OutOfMemoryException)
    {
        return AE_NO_MEMORY;
    }

    return AE_OK;
}


ACPI_STATUS
AcpiOsWritePort (
    ACPI_IO_ADDRESS         Address,
    UINT32                  Value,
    UINT32                  Width)
{
    switch (Width)
    {
    case 32:
        WritePort32(Address, Value);
        break;

    case 16:
        WritePort16(Address, static_cast<uint16_t>(Value));
        break;

    case 8:
        WritePort8(Address, static_cast<uint8_t>(Value));
        break;

    default:
        assert(false);
        return AE_BAD_PARAMETER;
    }

    return AE_OK;
}
