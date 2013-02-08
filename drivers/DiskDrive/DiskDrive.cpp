/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   IDE controller driver
 *   Desktop Core Driver
 **********************************************************/
#include <driver.h>
#include <io.h>
#include <sync.h>
#include <ide.h>
#include "DiskDrive.h"
using namespace Drivers;
using namespace Kernel;

//--- Built-in driver support ---//
#define DriverDefaultClass DiskDrive
DriverDefaultAddDevice;
DriverDefaultRead;
//-------------------------------//


///
/// \brief Construct a disk drive.
///
/// \param device   : Device object.
///
DiskDrive::DiskDrive(DeviceRAII device)
{
}

///
/// \brief Read from drive.
///
/// \param request  : Information about the read request.
/// \param buffer   : Buffer to store contents.
/// \param length   : Number of characters to read.
/// \param start    : Offset from which to begin reading.
///
/// \return Number of bytes read.
///
long long DiskDrive::Read(IoRequest* request, char* buffer, long long length, long long start)
{
    Ide::ReadRequest readRequest;
    readRequest.Buffer = buffer;
    readRequest.BufferSize = length;
    readRequest.NumSectors = length / 512;
    readRequest.StartSector = start / 512;

    request->ControlNext(static_cast<unsigned>(Ide::Operation::IdeRead),
                         0,
                         &readRequest,
                         IoRequest::Flags::Required);
    
    return length / 512 * 512;
}

///
/// \brief Driver initialization routine.
///
/// Creates Hard Disk device.
///
/// \param driver   : Driver object.
///
/// \throw NotFoundException    : The Primary IDE device was not found.
///
void Drivers::InitializeDriver(DriverRAII driver)
{
    auto ide = Open<Device>("/System/Devices/Primary IDE");
    if (!ide)
    {
        Driver::Create("/Boot Disk/Desktop/Drivers/Ide");
        ide = Open<Device>("/System/Devices/Primary IDE");
        if (!ide)
        {
            throw NotFoundException();
        }
    }

    auto drive = Device::Create("/System/Devices/Hard Disk", driver, CreateObjectFlags::Directory);
    drive->Attach(ide, Device::Position::Bottom);
}