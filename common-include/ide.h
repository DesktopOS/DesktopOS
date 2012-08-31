/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   IDE controller driver
*   Desktop Core Driver
**********************************************************/
#pragma once

namespace Drivers
{
    class Ide
    {
    public:
        struct DriveInfo
        {
            char Serial[21];
            char Firmware[9];
            char Model[41];
            unsigned short Cylinders;
            unsigned short Heads;
            unsigned short Sectors;
            unsigned short BytesPerSector;
            unsigned Size;
            bool HardDrive;
            bool Removable;
        };
        
        enum Flags
        {
            BSY = 0x80
        };

        enum class Operation
        {
            AtapiEject = 0x1b,
            AtapiRead = 0x28,
            IdeIdentify = 0xec,
            IdeRead = 0x20,
            None = 0,
            Packet = 0xa0
        };

        struct ReadRequest
        {
            char* Buffer;
            size_t BufferSize;
            unsigned NumSectors;
            unsigned StartSector;
        };

        Ide(Kernel::Device* device);

        void* Control(Kernel::IoRequest* request,
                      unsigned operation,
                      long long value,
                      void* buffer);

    private:
        void AsciiCopy(char* dest, const unsigned short* src, int size);
        void AtapiEject(int drive);
        void AtapiRead(int drive, ReadRequest* request);
        void CheckBusy();
        void IdeIdentify(int drive, DriveInfo* info);
        void IdeRead(int drive, ReadRequest* request);
        void InterruptHandler();
        void Packet(int drive);
        static void PrimaryInterruptHandler();
        static void SecondaryInterruptHandler();

        unsigned short* m_buffer;
        Kernel::EventRAII m_busy;
        Operation m_currentOperation;
        Kernel::Device* m_device;
        Kernel::Lock::Token m_lock;
        static int m_numControllers;
        unsigned m_numSectors;
        unsigned short m_port;
        static Ide* m_primaryController;
        static Ide* m_secondaryController;
    };
}