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
        enum class Operation
        {
            AtapiEject = 0x1b,
            AtapiRead = 0x28,
            IdeIdentify = 0xec,
            IdeRead = 0x20
        };

        Ide();

        void* Control(Kernel::IoRequest* request,
                      unsigned operation,
                      long long value,
                      void* buffer);

    private:
        void AtapiEject(int drive);

        static int m_numControllers;
        unsigned short m_port;
    };
}