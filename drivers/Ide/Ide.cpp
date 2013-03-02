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
#include <runtime.h>
#include <sync.h>
#include <ide.h>
#include <vector>
using namespace Drivers;
using namespace Kernel;

//--- Built-in driver support ---//
#define DriverDefaultClass Ide
DriverDefaultAddDevice;
DriverDefaultControl;
DriverDefaultInitialize;
//-------------------------------//

int Ide::m_hardDriveNum = 1;
int Ide::m_removableDriveNum = 1;


///
/// \brief Construct an IDE controller.
///
/// \param device   : Device object.
///
/// \throw NotImplementedException  : Too many controllers were constructed.
///
Ide::Ide(DeviceRAII device)
    : m_currentOperation(Command::None), m_device(device), m_numSectors(0)
{
    m_busy = Event::Create();

    auto irq = device->GetAttribute<long long>("InterruptLine");
    auto progIf = device->GetAttribute<long long>("ProgIf");

    if ((irq == 0xff) && (progIf & 0x80))
    {
        // Primary IDE controller.
        m_controlPort = 0x3f4;
        m_dataPort = 0x1f0;
        Interrupts::Register(14, reinterpret_cast<ThreadFunction>(&StaticInterruptHandler), this);

        IdentifyDevice(0);
        IdentifyDevice(1);
    }
    else if (irq == 0xff)
    {
        // Secondary controller.
        m_controlPort = 0x374;
        m_dataPort = 0x170;
        Interrupts::Register(15, reinterpret_cast<ThreadFunction>(&StaticInterruptHandler), this);
    }
    else
    {
        throw NotImplementedException();
    }
}

void Ide::AsciiCopy(char* dest, const unsigned short* src, int size)
{
    int n = 0;
    for (int i = 0; i < size; i++)
    {
        dest[n++] = src[i] / 256;
        dest[n++] = src[i] % 256;
    }

    dest[n] = 0;
}

void Ide::CheckBusy()
{
    m_busy->SetStatus(false);

    for (int i = 0; i < 5; i++)
    {
        ReadRegister(Register::AlternateStatus);
    }

    auto status = ReadRegister(Register::Status);
    if ((status & Status::BSY) || (status & Status::DRQ))
    {
        m_busy->Wait();
    }
}

void* Ide::Control(IoRequest& request, unsigned operation, long long value, void* buffer)
{
    switch (operation)
    {
    case static_cast<unsigned>(Command::ReadSectors):
        ReadSectors(static_cast<int>(value), reinterpret_cast<ReadRequest*>(buffer));
        break;
    default:
        throw NotImplementedException();
    }

    return nullptr;
}

void Ide::IdentifyDevice(int drive)
{
    Lock lock(m_lock);
    CheckBusy();

    std::vector<unsigned short> buffer(256);
    m_buffer = &buffer[0];
    m_currentOperation = Command::IdentifyDevice;

    WriteRegister(Register::DeviceHead, drive ? DeviceHead::DEV : 0);
    m_busy->SetStatus(false);
    SendCommand(Command::IdentifyDevice);

    if (ReadRegister(Register::AlternateStatus) & Status::DRDY)
    {
        m_busy->Wait();

        // Determine drive name based on characteristics.
        std::string path("/System/Devices/");
        int* num;
        if (buffer[0] & 0x80)
        {
            path += "Removable Drive";
            num = &m_removableDriveNum;
        }
        else
        {
            path += "Hard Drive";
            num = &m_hardDriveNum;
        }

        if (*num > 1)
        {
            path += " " + std::to_string(*num);
        }
        (*num)++;

        // Create disk drive device.
        Device::Info info;
        info.FullId = "DiskDrive";
        auto diskDevice = Device::Create(path,
                                         info,
                                         CreateObjectFlags::Directory |
                                         Device::Flags::DelayInitialization);

        // Pass our path to the disk driver and allow it to initialize the device.
        diskDevice->SetAttribute("Controller", m_device->GetPath());
        diskDevice->SetAttribute("Drive", drive);
        diskDevice->Initialize();
    }
    else
    {
        m_currentOperation = Command::None;
    }
}

void Ide::InitializeDriver(DriverRAII driver)
{
}

///
/// \brief Handle interrupt for the IDE channel.
///
void Ide::InterruptHandler()
{
    switch (m_currentOperation)
    {
    case Command::None:
        break;

    case Command::IdentifyDevice:
    case Command::ReadSectors:
        {
            DbgPrintf("this=%x", this);
            for (size_t i = 0; i < 256; i++)
            {
                m_buffer[i] = ReadRegister(Register::Data);
            }
        }
    }

    m_currentOperation = Command::None;
    m_busy->SetStatus(true);
}

unsigned short Ide::ReadRegister(Register reg)
{
    auto regVal = static_cast<unsigned short>(reg);
    auto port = (regVal & 0x80) ? m_controlPort : m_dataPort;
    port += (regVal & 0xf);

    switch (reg)
    {
    case Register::Data:
        return Port::Read16(port);
    default:
        return Port::Read8(port);
    }
}

void Ide::ReadSectors(int drive, ReadRequest* request)
{
    DbgPrintf("IdeRead head, numSectors=%u, start=%u", request->NumSectors, request->StartSector);
    if ((request->NumSectors * 512) > request->BufferSize)
    {
        throw OutOfBoundsException();
    }

    Lock lock(m_lock);

    auto deviceHead = DeviceHead::LBA |
                  (drive ? DeviceHead::DEV : 0) |
                  (request->StartSector >> 24 & 0xf);
    WriteRegister(Register::DeviceHead, deviceHead);
    CheckBusy();

    m_buffer = reinterpret_cast<unsigned short*>(request->Buffer);
    m_currentOperation = Command::ReadSectors;
    m_numSectors = request->NumSectors;
    m_busy->SetStatus(false);

    WriteRegister(Register::SectorCount, m_numSectors);
    WriteRegister(Register::SectorNumber, request->StartSector);
    WriteRegister(Register::CylinderLow, request->StartSector >> 8);
    WriteRegister(Register::CylinderHigh, request->StartSector >> 16);

    SendCommand(Command::ReadSectors);

    m_busy->Wait();
}

void Ide::SendCommand(Command command)
{
    WriteRegister(Register::Command, static_cast<unsigned char>(command));
}

void Ide::StaticInterruptHandler(Ide* ide)
{
    ide->InterruptHandler();
}

void Ide::WriteRegister(Register reg, unsigned char value)
{
    auto regVal = static_cast<unsigned short>(reg);
    auto port = (regVal & 0x80) ? m_controlPort : m_dataPort;
    port += (regVal & 0xf);
    Port::Write8(port, value);
}