/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   FAT file system
*   Desktop Core Driver
**********************************************************/
#pragma once

namespace Drivers
{
    class Fat
    {
    public:
        Fat(Kernel::DeviceRAII device);

        ///
        /// \brief Initialize driver.
        ///
        /// \param driver   : Fat driver object.
        ///
        static void InitializeDriver(Kernel::DriverRAII driver);

        static void Notify(Kernel::DeviceRAII volume);

        long long Query(Kernel::IoRequest& request,
                        void* object,
                        Kernel::Object::QueryType type,
                        void* buffer,
                        long long length,
                        long long start);

    private:
        Kernel::ObjectRAII QueryOpen(const char* path);

        static Kernel::DriverRAII m_driver;

        struct Info
        {
            void Parse(Kernel::DeviceRAII volume);
            
            unsigned short BPB_BytsPerSec;
            unsigned short BPB_FATSz16;
            unsigned BPB_FATSz32;
            unsigned char BPB_NumFATs;
            unsigned short BPB_ResvdSecCnt;
            unsigned BPB_RootClus;
            unsigned short BPB_RootEntCnt;
            unsigned char BPB_SecPerClus;
            unsigned short BPB_TotSec16;
            unsigned BPB_TotSec32;
            unsigned CountofClusters;
            unsigned DataSec;
            unsigned FATSz;
            unsigned char FatType;
            unsigned FirstDataSector;
            unsigned FirstRootDirSecNum;
            unsigned RootDirSectors;
            unsigned TotSec;
        };

        static int ClusterToSector(const Info& info, int N);

        Kernel::DeviceRAII m_volume;
        Info m_info;
    };
}