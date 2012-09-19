/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include <climits>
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

#define THROW_ON_FAILURE(x) if (x != AE_OK) throw InvalidOperationException();


///
/// \brief Initialize ACPI power device.
///
/// \param device   : Device object.
///
Acpi::Acpi(Device* device)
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
void* Acpi::Control(IoRequest* request, unsigned operation, long long value, void* buffer)
{
    auto control = static_cast<PowerControl>(operation);
    switch (control)
    {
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
void Drivers::InitializeDriver(Driver* driver)
{
    THROW_ON_FAILURE(AcpiInitializeSubsystem());
    THROW_ON_FAILURE(AcpiInitializeTables(nullptr, 16, true));
    THROW_ON_FAILURE(AcpiLoadTables());

    Device::Create("/System/Devices/Power", driver);

    /*THROW_ON_FAILURE(AcpiWalkNamespace(ACPI_TYPE_ANY,
                                       ACPI_ROOT_OBJECT,
                                       ACPI_UINT32_MAX,
                                       &DisplayObject,
                                       nullptr,
                                       nullptr,
                                       nullptr));*/
}