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
DriverDefaultInitialize;
DriverDefaultRead;
//-------------------------------//


///
/// \brief Construct a disk drive.
///
/// \param device   : Device object.
///
DiskDrive::DiskDrive(DeviceRAII device)
{
    auto controller = Open<Device>(device->GetAttribute<std::string>("Controller"));
    device->Attach(controller, Device::Position::Bottom);
    DbgPrintf("Initialized disk drive '%s' with controller '%s'", device->GetPath().c_str(), controller->GetPath().c_str());
}

void DiskDrive::InitializeDriver(DriverRAII driver)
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
long long DiskDrive::Read(IoRequest& request, char* buffer, long long length, long long start)
{
    Ide::ReadRequest readRequest;
    readRequest.Buffer = buffer;
    readRequest.BufferSize = length;
    readRequest.NumSectors = length / 512;
    readRequest.StartSector = start / 512;

    request.ControlNext(static_cast<unsigned>(Ide::Command::ReadSectors),
                        0,
                        &readRequest,
                        IoRequest::Flags::Required);
    
    return length / 512 * 512;
}