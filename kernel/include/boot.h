/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Boot functions
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <multiboot2.h>

namespace Kernel
{
    class Boot
    {
    public:
        static void ParseMultibootInfo(multiboot_tag* tag);
    };
}