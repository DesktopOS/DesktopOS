/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Acpi driver
*   Desktop Core Driver
**********************************************************/
#include <climits>
#include <cstdlib>
#include <io.h>
#include <driver.h>
#include "acpi.h"
#include "AcpiDriver.h"
using namespace Drivers;
using namespace Kernel;

//--- Built-in driver support ---//
#define DriverDefaultClass Acpi
DriverDefaultAddDevice;
DriverDefaultControl;
//-------------------------------//

#define THROW_ON_FAILURE(x) if (x != AE_OK) { DbgPrintf("Acpi failure: %x", x); throw InvalidOperationException(); }


///
/// \brief Initialize ACPI power device.
///
/// \param device   : Device object.
///
Acpi::Acpi(DeviceRAII device)
{
}

///
/// \brief Handle a power request.
///
/// Supports the following operations:
///     Shutdown    : Shut down the system.
///
/// \param request      : Information about the control request.
/// \param operation    : Which operation to perform.
/// \param value        : Dependent on operation.
/// \param buffer       : Dependent on operation.
///
/// \throw NotImplementedException  : The operation is not supported.
///
/// \return nullptr.
///
void* Acpi::Control(IoRequest& request, unsigned operation, long long value, void* buffer)
{
    auto control = static_cast<PowerControl>(operation);
    switch (control)
    {
    case PowerControl::BatteryInfo:
        {
            ACPI_BUFFER buffer;
            buffer.Length = ACPI_ALLOCATE_BUFFER;
            char path[] = "\\_SB_.BAT1._BST";
            THROW_ON_FAILURE(AcpiEvaluateObject(0, path, nullptr, &buffer));

            auto package = reinterpret_cast<ACPI_OBJECT*>(buffer.Pointer);
            auto info = package->Package.Elements;

            DbgPrintf("state %x - rate %x - remain %x - volt %x", info[0].Integer.Value, info[1].Integer.Value, info[2].Integer.Value, info[3].Integer.Value);

            AcpiOsFree(buffer.Pointer);
            break;
        }
    case PowerControl::Shutdown:
        {
            DisabledInterruptsRegion dir;
            AcpiEnterSleepStatePrep(5);
            AcpiEnterSleepState(5);
        }
    }

    return nullptr;
}

ACPI_STATUS
DisplayObject (
    ACPI_HANDLE             ObjHandle,
    UINT32                  Level,
    void                    *Context,
    void                    **ReturnValue)
{
    ACPI_BUFFER buffer;
    buffer.Length = 256;
    buffer.Pointer = malloc(256);
    THROW_ON_FAILURE(AcpiGetName(ObjHandle, ACPI_FULL_PATHNAME, &buffer));
    DbgPrintf("%s", buffer.Pointer);
    free(buffer.Pointer);
    return AE_OK;
}

///
/// \brief Perform ACPI initialization.
///
/// \param driver   : Driver object.
///
void Drivers::InitializeDriver(DriverRAII driver)
{
    DbgPrintf("Initializing ACPI subsystem");
    THROW_ON_FAILURE(AcpiInitializeSubsystem());

    DbgPrintf("Initializing ACPI tables");
    THROW_ON_FAILURE(AcpiInitializeTables(nullptr, 16, true));

    DbgPrintf("Loading ACPI tables");
    THROW_ON_FAILURE(AcpiLoadTables());

    DbgPrintf("Enabling ACPI subsystem");
    THROW_ON_FAILURE(AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION));

    DbgPrintf("Initializing ACPI objects");
    THROW_ON_FAILURE(AcpiInitializeObjects(ACPI_FULL_INITIALIZATION));

    Device::Info info;
    info.Driver = driver;
    Device::Create("/System/Devices/Power", info);

    /*THROW_ON_FAILURE(AcpiWalkNamespace(ACPI_TYPE_ANY,
                                       ACPI_ROOT_OBJECT,
                                       ACPI_UINT32_MAX,
                                       &DisplayObject,
                                       nullptr,
                                       nullptr,
                                       nullptr));*/
}