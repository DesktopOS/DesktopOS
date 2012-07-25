/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   System call support
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>

namespace Kernel
{
    using namespace Desktop;

    class SystemCalls
    {
    private:
        static Status Handler(int call, void* parameters);
    };
}