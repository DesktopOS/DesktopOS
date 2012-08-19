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
            None = 0
        };

        Ide(Kernel::Device* device);

        void* Control(Kernel::IoRequest* request,
                      unsigned operation,
                      long long value,
                      void* buffer);

    private:
        void AtapiEject(int drive);
        void CheckBusy(int drive);
        void InterruptHandler();
        void Packet(int drive);
        static void PrimaryInterruptHandler();
        static void SecondaryInterruptHandler();

        Kernel::EventRAII m_busy;
        Operation m_currentOperation;
        Kernel::Device* m_device;
        Kernel::Lock::Token m_lock;
        static int m_numControllers;
        unsigned short m_port;
        static Ide* m_primaryController;
        static Ide* m_secondaryController;
    };
}