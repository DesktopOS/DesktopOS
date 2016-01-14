/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   System call support
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>

namespace Kernel
{
    using namespace Muon;

    class SystemCalls
    {
    private:
        static Status Handler(int call, void* parameters);
    };
}