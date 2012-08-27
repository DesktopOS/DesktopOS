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
#include <sync.h>
#include <ide.h>
using namespace Drivers;
using namespace Kernel;

int Ide::m_numControllers = 0;
Ide* Ide::m_primaryController = nullptr;
Ide* Ide::m_secondaryController = nullptr;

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


///
/// \brief Construct an IDE controller.
///
/// \param device   : Device object.
///
/// \throw NotImplementedException  : Too many controllers were constructed.
///
Ide::Ide(Device* device)
    : m_currentOperation(Operation::None), m_device(device)
{
    if (m_numControllers == 0)
    {
        // Primary controller.
        m_port = 0x1f0;
        m_primaryController = this;
        Interrupts::Register(46, &PrimaryInterruptHandler);
    }
    else if (m_numControllers == 1)
    {
        // Secondary controller.
        m_port = 0x170;
        m_secondaryController = this;
        Interrupts::Register(47, &SecondaryInterruptHandler);
    }
    else
    {
        throw NotImplementedException();
    }

    AtomicIncrement(m_numControllers);
    m_busy = Event::Create();
}

///
/// \brief Handle an ATAPI drive ejection request.
///
/// \param drive    : Identifier of drive to eject.
///
void Ide::AtapiEject(int drive)
{
    Lock lock(m_lock);
    Packet(drive);

    m_currentOperation = Operation::AtapiEject;

    Port::Write16(m_port, 0x001b);
    Port::Read8(0x376);
    Port::Write16(m_port, 0);
    Port::Read8(0x376);
    Port::Write16(m_port, 0x0002);
    Port::Read8(0x376);
    Port::Write16(m_port, 0);
    Port::Read8(0x376);
    Port::Write16(m_port, 0);
    Port::Read8(0x376);
    Port::Write16(m_port, 0);
    Port::Read8(0x376);

    m_busy->SetStatus(false);
    m_busy->Wait();

    Port::Read8(0x376);
}

///
/// \brief Block if the drive is busy.
///
/// \param drive    : Drive identifier.
///
void Ide::CheckBusy(int drive)
{
    auto status = Port::Read8(m_port + 7);
    if (status & Flags::BSY)
    {
        m_busy->SetStatus(false);
        m_busy->Wait();
    }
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
    case static_cast<unsigned>(Operation::AtapiEject):
        AtapiEject(static_cast<int>(value));
        break;
    case static_cast<unsigned>(Operation::AtapiRead):
        break;
    case static_cast<unsigned>(Operation::IdeIdentify):
        break;
    case static_cast<unsigned>(Operation::IdeRead):
        break;
    default:
        throw NotImplementedException();
    }

    return nullptr;
}

///
/// \brief Handle interrupt for the IDE channel.
///
void Ide::InterruptHandler()
{
    switch (m_currentOperation)
    {
    case Operation::AtapiEject:
        break;
    }

    m_currentOperation = Operation::None;
    m_busy->SetStatus(true);
}

///
///
///
void Ide::Packet(int drive)
{
    CheckBusy(drive);
}

///
/// \brief Handle interrupts for primary IDE controller.
///
void Ide::PrimaryInterruptHandler()
{
    m_primaryController->InterruptHandler();
}

///
/// \brief Handle interrupts for secondary IDE controller.
///
void Ide::SecondaryInterruptHandler()
{
    m_secondaryController->InterruptHandler();
}