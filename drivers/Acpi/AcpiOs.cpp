/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Acpi OS interface layer
*   Muon Core Driver
**********************************************************/
#include "AcpiMuon.h"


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


ACPI_STATUS
AcpiOsCreateSemaphore (
    UINT32                  MaxUnits,
    UINT32                  InitialUnits,
    ACPI_SEMAPHORE          *OutHandle)
{
    try
    {
        *OutHandle = Semaphore::Create(InitialUnits, MaxUnits).detach();
    }
    catch (InvalidParameterException)
    {
        return AE_BAD_PARAMETER;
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


ACPI_STATUS
AcpiOsDeleteSemaphore (
    ACPI_SEMAPHORE          Handle)
{
    reinterpret_cast<Semaphore *>(Handle)->Close();
    return AE_OK;
}


ACPI_STATUS
AcpiOsExecute (
    ACPI_EXECUTE_TYPE       Type,
    ACPI_OSD_EXEC_CALLBACK  Function,
    void                    *Context)
{
    if (!Function)
    {
        return AE_BAD_PARAMETER;
    }

    try
    {
        Thread::Create(reinterpret_cast<ThreadFunction>(Function), Context)->Start();
    }
    catch (OutOfMemoryException)
    {
        return AE_NO_MEMORY;
    }

    return AE_OK;
}


void
AcpiOsFree (
    void *                  Memory)
{
    free(Memory);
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


ACPI_THREAD_ID
AcpiOsGetThreadId (
    void)
{
    return Thread::Current()->GetId();
}


UINT64
AcpiOsGetTimer (
    void)
{
    return GetMonotonicTicks() * 10;
}


ACPI_STATUS
AcpiOsInitialize (
    void)
{
    return AE_OK;
}


ACPI_STATUS
AcpiOsInstallInterruptHandler (
    UINT32                  InterruptNumber,
    ACPI_OSD_HANDLER        ServiceRoutine,
    void                    *Context)
{
    DbgPrintf("ACPI installing interrupt handler %u", InterruptNumber);
    InstallInterruptHandler(InterruptNumber,
                            reinterpret_cast<IsrFunction>(ServiceRoutine),
                            Context);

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


void ACPI_INTERNAL_VAR_XFACE
AcpiOsPrintf (
    const char              *Format,
    ...)
{
    std::va_list args;
    va_start(args, Format);
    va_end(args);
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
AcpiOsReadPciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Reg,
    UINT64                  *Value,
    UINT32                  Width)
{
    *Value = 0;

    if (PciId->Segment)
    {
        assert(false);
    }

    for (int i = 0; i <= Width / 64; ++i)
    {
        uint32_t address = 0x80000000 |
                           (PciId->Bus << 16) |
                           (PciId->Device << 11) |
                           (PciId->Function << 8) |
                           (Reg & 0xfc);

        uint64_t value;
        WritePort32(0xcf8, address);
        value = ReadPort32(0xcfc);

        uint32_t mask;
        switch (Width)
        {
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
            Panic("Fatal AML error");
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
AcpiOsSignalSemaphore (
    ACPI_SEMAPHORE          Handle,
    UINT32                  Units)
{
    try
    {
        auto semaphore = reinterpret_cast<Semaphore *>(Handle);
        semaphore->Release(Units);
    }
    catch (InvalidParameterException)
    {
        return AE_BAD_PARAMETER;
    }

    return AE_OK;
}


void
AcpiOsSleep (
    UINT64                  Milliseconds)
{
    Sleep(Milliseconds * 1000);
}


void
AcpiOsStall (
    UINT32                  Microseconds)
{
    Stall(Microseconds);
}


ACPI_STATUS
AcpiOsTableOverride (
    ACPI_TABLE_HEADER       *ExistingTable,
    ACPI_TABLE_HEADER       **NewTable)
{
    *NewTable = nullptr;
    return AE_OK;
}


ACPI_STATUS
AcpiOsTerminate (
    void)
{
    return AE_OK;
}


void
AcpiOsUnmapMemory (
    void                    *LogicalAddress,
    ACPI_SIZE               Size)
{
    UnmapIoSpace(LogicalAddress, Size);
}


void
AcpiOsWaitEventsComplete (
    void)
{
}


ACPI_STATUS
AcpiOsWaitSemaphore (
    ACPI_SEMAPHORE          Handle,
    UINT32                  Units,
    UINT16                  Timeout)
{
    try
    {
        auto semaphore = reinterpret_cast<Semaphore *>(Handle);
        if (Timeout == ACPI_WAIT_FOREVER)
        {
            semaphore->Wait();
        }
        else
        {
            semaphore->Wait(static_cast<uint64_t>(Timeout) * 1000);
        }
    }
    catch (InvalidParameterException)
    {
        return AE_BAD_PARAMETER;
    }

    return AE_OK;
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
AcpiOsWritePciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Reg,
    UINT64                  Value,
    UINT32                  Width)
{
    if (PciId->Segment)
    {
        assert(false);
    }

    for (int i = 0; i <= Width / 64; ++i)
    {
        uint32_t address = 0x80000000 |
                           (PciId->Bus << 16) |
                           (PciId->Device << 11) |
                           (PciId->Function << 8) |
                           (Reg & 0xfc);

        uint32_t mask;
        switch (Width)
        {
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

        WritePort32(0xcf8, address);
        auto value = ReadPort32(0xcfc);
        WritePort32(0xcf8, address);
        mask <<= (Reg & 2) * 8;
        value &= ~mask;
        value |= static_cast<uint32_t>(Value) & mask;
        WritePort32(0xcfc, value);

        Reg += 8;
        Value >>= 32;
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
