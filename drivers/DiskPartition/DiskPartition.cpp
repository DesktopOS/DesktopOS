/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Disk partition driver
 *   Desktop Core Driver
 **********************************************************/
#include <driver.h>
#include <io.h>
#include <runtime.h>
#include <vector>
#include "DiskPartition.h"
using namespace Drivers;
using namespace Kernel;

char* DiskPartition::m_bootSector = nullptr;
int DiskPartition::m_bootSectorOffset = 0;
DriverRAII DiskPartition::m_driver;

//--- Built-in driver support ---//
#define DriverDefaultClass DiskPartition
DriverDefaultAddDevice;
DriverDefaultInitialize;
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
    m_disk = Open<Device>(Path::GetParentPath(device->GetPath()));
    m_size = device->GetAttribute<long long>("Size");
    m_start = device->GetAttribute<long long>("Start");
}

/*void DiskPartition::IdentifyAndHandle(const char* path)
{
    auto disk = Open(path);

    std::vector<char> bootSector(512);
    disk->Read(&bootSector[0], 512, 0);

    int n = 1;
    for (int offset = 0x1be; offset < 0x1fe; offset += 0x10)
    {
        if (bootSector[offset + 4])
        {
            DbgPrintf("Creating partition %d", n);
            std::string name(path);
            name += "/Partition " + std::to_string(n++);
            //auto partition = Device::Create(name, m_driver, Device::Flags::DelayInitialization);

            auto s4 = bootSector[offset + 0xf];
            auto s3 = bootSector[offset + 0xe];
            auto s2 = bootSector[offset + 0xd];
            auto s1 = bootSector[offset + 0xc];
            unsigned size = ((s4 << 24) + (s3 << 16) + (s2 << 8) + s1) * 512;
            //partition->SetAttribute("Size", size);

            s4 = bootSector[offset + 0xb];
            s3 = bootSector[offset + 0xa];
            s2 = bootSector[offset + 0x9];
            s1 = bootSector[offset + 0x8];
            unsigned start = ((s4 << 24) + (s3 << 16) + (s2 << 8) + s1) * 512;
            //partition->SetAttribute("Start", start);

            //partition->Initialize();
        }
    }
}*/

void DiskPartition::InitializeDriver(DriverRAII driver)
{
    m_driver = driver;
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
long long DiskPartition::Read(IoRequest& request, char* buffer, long long length, long long start)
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
long long DiskPartition::Write(IoRequest& request,
                               const char* buffer,
                               long long length,
                               long long start)
{
    if (length > (m_size - start))
    {
        throw OutOfBoundsException();
    }

    return m_disk->Write(buffer, length, m_start + start);
}