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
using namespace Drivers;
using namespace Kernel;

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
void Drivers::InitializeDriver(DriverRAII driver)
{
}


///
/// \brief Construct an IDE controller.
///
/// \param device   : Device object.
///
/// \throw NotImplementedException  : Too many controllers were constructed.
///
Ide::Ide(DeviceRAII device)
    : m_buffer(nullptr), m_currentOperation(Operation::None), m_numSectors(0)
{
    auto irq = device->GetAttribute<long long>("InterruptLine");
    auto progIf = device->GetAttribute<long long>("ProgIf");

    if ((irq == 0xff) && (progIf & 0x80))
    {
        // Primary IDE controller.
        m_port = 0x1f0;
        Interrupts::Register(14, reinterpret_cast<ThreadFunction>(&StaticInterruptHandler), this);

        // Create disk drive device.
        auto diskDriver = Open<Driver>("/System/Drivers/DiskDrive");
        auto drive = Device::Create("/System/Devices/Hard Disk",
                                    diskDriver,
                                    CreateObjectFlags::Directory |
                                    Device::Flags::DelayInitialization);

        // Pass our path to the disk driver and allow it to initialize the device.
        drive->SetAttribute("Controller", device->GetPath());
        drive->Initialize();
    }
    else if (irq == 0xff)
    {
        // Secondary controller.
        m_port = 0x170;
        Interrupts::Register(15, reinterpret_cast<ThreadFunction>(&StaticInterruptHandler), this);
    }
    else
    {
        throw NotImplementedException();
    }

    m_busy = Event::Create();
}

///
/// \brief Copy characters from short to char buffer and null terminate the string.
///
/// \param dest : Destination buffer.
/// \param src  : Source buffer.
/// \param size : Number of elements in source buffer.
///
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
    m_busy->SetStatus(false);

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

    m_busy->Wait();

    Port::Read8(0x376);
}

///
/// \brief Handle an ATAPI read request.
///
/// \param drive    : Drive identifier.
/// \param request  : Read request information.
///
/// \throw OutOfBoundsException  : The buffer is too small.
///
void Ide::AtapiRead(int drive, ReadRequest* request)
{
    if ((request->NumSectors * 2048) > request->BufferSize)
    {
        throw OutOfBoundsException();
    }

    Lock lock(m_lock);
    Packet(drive);

    m_buffer = reinterpret_cast<unsigned short*>(request->Buffer);
    m_currentOperation = Operation::AtapiRead;
    m_numSectors = request->NumSectors;
    m_busy->SetStatus(false);

    Port::Write16(m_port, 0x28);
    Port::Read8(0x376);
    Port::Write16(m_port,
                  (request->StartSector >> 24 & 0xff) + (request->StartSector >> 8 & 0xff00));
    Port::Read8(0x376);
    Port::Write16(m_port,
                  (request->StartSector >> 8 & 0xff) + (request->StartSector << 8 & 0xff00));
    Port::Read8(0x376);
    Port::Write16(m_port, request->NumSectors & 0xff00);
    Port::Read8(0x376);
    Port::Write16(m_port, request->NumSectors & 0xff);
    Port::Read8(0x376);
    Port::Write16(m_port, 0);
    Port::Read8(0x376);

    m_busy->Wait();

    Port::Read8(0x376);
}

///
/// \brief Block if the drive is busy.
///
void Ide::CheckBusy()
{
    m_busy->SetStatus(false);
    auto status = Port::Read8(m_port + 7);

    if (status & Flags::BSY)
    {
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
void* Ide::Control(IoRequest& request, unsigned operation, long long value, void* buffer)
{
    switch (operation)
    {
    case static_cast<unsigned>(Operation::AtapiEject):
        AtapiEject(static_cast<int>(value));
        break;
    case static_cast<unsigned>(Operation::AtapiRead):
        AtapiRead(static_cast<int>(value), reinterpret_cast<ReadRequest*>(buffer));
        break;
    case static_cast<unsigned>(Operation::IdeIdentify):
        IdeIdentify(static_cast<int>(value), reinterpret_cast<DriveInfo*>(buffer));
        break;
    case static_cast<unsigned>(Operation::IdeRead):
        IdeRead(static_cast<int>(value), reinterpret_cast<ReadRequest*>(buffer));
        break;
    default:
        throw NotImplementedException();
    }

    return nullptr;
}

///
/// \brief Retrieve information about a drive.
///
/// \param drive    : Drive identifier.
/// \param info     : Drive information.
///
void Ide::IdeIdentify(int drive, DriveInfo* info)
{
    Lock lock(m_lock);
    CheckBusy();

    m_buffer = new unsigned short[256];
    
    try
    {
        m_currentOperation = Operation::IdeIdentify;
        Port::Write8(m_port + 6, 0xa0 + (drive ? 0x10 : 0));
        m_busy->SetStatus(false);

        if (m_port == 0x1f0)
        {
            Port::Write8(m_port + 7, 0xec);
            m_busy->Wait();

            AsciiCopy(info->Serial, m_buffer + 10, 10);
            AsciiCopy(info->Firmware, m_buffer + 23, 4);
            AsciiCopy(info->Model, m_buffer + 27, 20);

            info->Cylinders = m_buffer[54];
            info->Heads = m_buffer[55];
            info->Sectors = m_buffer[56];
            info->BytesPerSector = 512;
            info->Size = m_buffer[1] * m_buffer[3] * m_buffer[6] / 2;
            info->HardDrive = m_buffer[0] & 0x40;
            info->Removable = m_buffer[0] & 0x80;
        }
        else
        {
            Port::Write8(m_port + 7, 0xa1);
            m_busy->Wait();

            AsciiCopy(info->Serial, m_buffer + 10, 10);
            AsciiCopy(info->Firmware, m_buffer + 23, 4);
            AsciiCopy(info->Model, m_buffer + 27, 20);

            info->HardDrive = false;
            info->Removable = true;
        }
    }
    catch (...)
    {
        delete[] m_buffer;
        throw;
    }

    delete[] m_buffer;
}

///
/// \brief Handle an IDE read request.
///
/// \param drive    : Drive identifier.
/// \param request  : Read request information.
///
/// \throw OutOfBoundsException  : The buffer is too small.
///
void Ide::IdeRead(int drive, ReadRequest* request)
{
    DbgPrintf("IdeRead head, numSectors=%u, start=%u", request->NumSectors, request->StartSector);
    if ((request->NumSectors * 512) > request->BufferSize)
    {
        throw OutOfBoundsException();
    }

    Lock lock(m_lock);
    CheckBusy();

    m_buffer = reinterpret_cast<unsigned short*>(request->Buffer);
    m_currentOperation = Operation::IdeRead;
    m_numSectors = request->NumSectors;
    m_busy->SetStatus(false);

    Port::Write8(m_port + 2, m_numSectors);
    Port::Write8(m_port + 3, request->StartSector & 0xffff);
    Port::Write8(m_port + 4, request->StartSector >> 8 & 0xffff);
    Port::Write8(m_port + 5, request->StartSector >> 16 & 0xffff);
    Port::Write8(m_port + 6, 0x40 + (drive ? 0x10 : 0) + (request->StartSector >> 24 & 0xff));
    Port::Write8(m_port + 7, 0x20);

    m_busy->Wait();
}

///
/// \brief Handle interrupt for the IDE channel.
///
void Ide::InterruptHandler()
{
    switch (m_currentOperation)
    {
    case Operation::AtapiEject:
    case Operation::None:
    case Operation::Packet:
        break;
    case Operation::AtapiRead:
    case Operation::IdeRead:
        {
            DbgPrintf("IdeRead interrupt m_numSectors = %u, buf = %x", m_numSectors, m_buffer);
            for (size_t i = 0; i < m_numSectors * 256; i++)
            {
                m_buffer[i] = Port::Read16(m_port);
            }
        }
    case Operation::IdeIdentify:
        {
            for (size_t i = 0; i < 256; i++)
            {
                m_buffer[i] = Port::Read16(m_port);
            }
        }
    }

    m_currentOperation = Operation::None;
    DbgPrintf("Done1");
    m_busy->SetStatus(true);
    DbgPrintf("Done2");
}

///
/// \brief Start a request for a specified drive.
///
/// \param drive    : Drive identifier.
///
void Ide::Packet(int drive)
{
    Lock lock(m_lock);
    CheckBusy();

    m_currentOperation = Operation::Packet;

    Port::Write8(m_port + 1, 0);
    Port::Write8(m_port + 2, 0);
    Port::Write8(m_port + 3, 0);
    Port::Write8(m_port + 4, 0xff);
    Port::Write8(m_port + 5, 0xff);
    Port::Write8(m_port + 6, drive ? 0x10 : 0);
    Port::Write8(m_port + 7, 0xa0);

    while ((Port::Read8(m_port + 7) & 0x88) != 8);
}

///
/// \brief Handle interrupts for primary IDE controller.
///
void Ide::StaticInterruptHandler(Ide* ide)
{
    ide->InterruptHandler();
}