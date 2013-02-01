/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel-mode test suite
*   Desktop Core Driver
**********************************************************/
#pragma once
#include <object.h>

namespace Drivers
{
    class Test
    {
    public:
        explicit Test(Kernel::ObjectRAII console);

        void HeapTest();

    private:
        Kernel::ObjectRAII m_console;
    };
}