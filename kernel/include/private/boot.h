/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Boot and early initialization (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <multiboot2.h>

namespace Muon
{
    void ParseMultibootInfo(multiboot_tag *multiboot);

    /**
     * This function performs early kernel initialization.
     *
     * @param Magic - Multiboot2 magic number.
     * @param Multiboot - Start of Multiboot2 tag structures.
     */
    void Startup(unsigned magic, multiboot_tag* multiboot);
}
