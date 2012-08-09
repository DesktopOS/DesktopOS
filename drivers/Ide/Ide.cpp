/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   IDE controller driver
*   Desktop Core Driver
**********************************************************/
#include <driver.h>
#include <exceptions.h>
#include <io.h>
#include <ide.h>
using namespace Drivers;
using namespace Kernel;

int Ide::m_numControllers = 0;

//--- Built-in driver support ---//
#define DriverDefaultClass Ide
DriverDefaultAddDevice;
DriverDefaultControl;
//-------------------------------//


///
/// \brief Driver initialization routine.
///
/// Creates primary and secondary IDE devices.
///
/// \param driver   : Driver object.
///
void Drivers::InitializeDriver(Driver* driver)
{
    Device::Create("/System/Devices/Primary IDE", driver);
    Device::Create("/System/Devices/Secondary IDE", driver);
}

Ide::Ide()
{
    if (m_numControllers == 0)
    {
        // Primary controller.
        m_port = 0x1f0;
    }
    else if (m_numControllers == 1)
    {
        // Secondary controller.
        m_port = 0x170;
    }
    else
    {
        throw NotImplementedException();
    }

    m_numControllers++;
}

void Ide::AtapiEject(int drive)
{
}

///
/// \brief Perform device-specific operation.
///
/// Supports the following operations:
///     AtapiEject  : Eject the drive.
///     AtapiRead   : Perform a read operation on an ATAPI drive.
///     IdeIdentify : Identify drive.
///     IdeRead     : Perform a read operation on an IDE drive.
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
void* Ide::Control(IoRequest* request, unsigned operation, long long value, void* buffer)
{
    switch (operation)
    {
    case Operation::AtapiEject:
        AtapiEject(static_cast<int>(value));
        break;
    case Operation::AtapiRead:
        break;
    case Operation::IdeIdentify:
        break;
    case Operation::IdeRead:
        break;
    default:
        throw NotImplementedException();
    }

    return nullptr;
}