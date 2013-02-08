/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Disk partition driver
 *   Desktop Core Driver
 **********************************************************/
#include <driver.h>
#include <io.h>
#include "DiskPartition.h"
using namespace Drivers;
using namespace Kernel;

char* DiskPartition::m_bootSector = nullptr;
int DiskPartition::m_bootSectorOffset = 0;
Device* DiskPartition::m_disk;

//--- Built-in driver support ---//
#define DriverDefaultClass DiskPartition
DriverDefaultAddDevice;
DriverDefaultRead;
DriverDefaultWrite;
//-------------------------------//


///
/// \brief Construct a disk partition.
///
/// \param device   : Device object.
///
DiskPartition::DiskPartition(DeviceRAII device)
{
    unsigned s4 = m_bootSector[m_bootSectorOffset + 0xf];
    unsigned s3 = m_bootSector[m_bootSectorOffset + 0xe];
    unsigned s2 = m_bootSector[m_bootSectorOffset + 0xd];
    unsigned s1 = m_bootSector[m_bootSectorOffset + 0xc];
    m_size = ((s4 << 24) + (s3 << 16) + (s2 << 8) + s1) * 512;

    s4 = m_bootSector[m_bootSectorOffset + 0xb];
    s3 = m_bootSector[m_bootSectorOffset + 0xa];
    s2 = m_bootSector[m_bootSectorOffset + 0x9];
    s1 = m_bootSector[m_bootSectorOffset + 0x8];
    m_start = ((s4 << 24) + (s3 << 16) + (s2 << 8) + s1) * 512;
}

///
/// \brief Read from partition.
///
/// \param request  : Information about the read request.
/// \param buffer   : Buffer to store contents.
/// \param length   : Number of characters to read.
/// \param start    : Offset from which to begin reading.
///
/// \throw OutOfBoundsException : The request exceeded the partition size.
///
/// \return Number of bytes read.
///
long long DiskPartition::Read(IoRequest* request, char* buffer, long long length, long long start)
{
    if (length > (m_size - start))
    {
        throw OutOfBoundsException();
    }

    return m_disk->Read(buffer, length, m_start + start);
}

///
/// \brief Write to partition.
///
/// \param request  : Information about the write request.
/// \param buffer   : Data to write.
/// \param length   : Number of characters to write.
/// \param start    : Offset at which to begin writing.
///
/// \throw OutOfBoundsException : The request exceeded the partition size.
///
/// \return Number of bytes read.
///
long long DiskPartition::Write(IoRequest* request, const char* buffer, long long length, long long start)
{
    if (length > (m_size - start))
    {
        throw OutOfBoundsException();
    }

    return m_disk->Write(buffer, length, m_start + start);
}

///
/// \brief Driver initialization routine.
///
/// Creates Partition devices.
///
/// \param driver   : Driver object.
///
/// \throw NotFoundException    : The Hard Disk device was not found.
///
void Drivers::InitializeDriver(DriverRAII driver)
{
    auto disk = Open<Device>("/System/Devices/Hard Disk");
    if (!disk)
    {
        Driver::Create("/Boot Disk/Desktop/Drivers/DiskDrive");
        disk = Open<Device>("/System/Devices/Hard Disk");
        if (!disk)
        {
            throw NotFoundException();
        }
    }

    DiskPartition::m_disk = disk.get();
    DiskPartition::m_bootSector = new char[512];
    disk->Read(DiskPartition::m_bootSector, 512, 0);
    DbgPrintf("buffer %x", DiskPartition::m_bootSector);
    Breakpoint();

    int n = 0;
    for (DiskPartition::m_bootSectorOffset = 0x1be;
         DiskPartition::m_bootSectorOffset < 0x1fe;
         DiskPartition::m_bootSectorOffset += 0x10, n++)
    {
        if (DiskPartition::m_bootSector[DiskPartition::m_bootSectorOffset + 4])
        {
            DbgPrintf("Creating partition %d", n);
            std::string name("/System/Devices/Hard Disk/Partition ");
            name.append(std::to_string(n));
            auto partition = Device::Create(name, driver);
        }
    }
}
