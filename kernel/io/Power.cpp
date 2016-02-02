/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Power management
*   Muon Kernel Core Component
**********************************************************/
#include <MuonKernel.h>


///
/// \brief Shut down the system.
///
/// \return Does not return.
///
void Power::Shutdown()
{
    auto power = Object::Open<Device>("/System/Devices/Power");
    power->Control(static_cast<unsigned>(Acpi::PowerControl::BatteryInfo));
    power->Control(static_cast<unsigned>(Acpi::PowerControl::Shutdown));
}
