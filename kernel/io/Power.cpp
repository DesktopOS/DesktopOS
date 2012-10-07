/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Power management
*   Desktop Kernel Core Component
**********************************************************/
#include <io.h>
#include <object.h>
#include <AcpiDriver.h>
using namespace Kernel;


///
/// \brief Shut down the system.
///
/// \return Does not return.
///
void Power::Shutdown()
{
    auto power = Open<Device>("/System/Devices/Power");
    power->Control(static_cast<unsigned>(Drivers::Acpi::PowerControl::BatteryInfo));
    power->Control(static_cast<unsigned>(Drivers::Acpi::PowerControl::Shutdown));
}