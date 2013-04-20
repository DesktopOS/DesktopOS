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
    private:
        static void LoadBootDrivers();
        static void ParseMemoryMap();
        static void ParseMultibootInfo();
        static void Startup(unsigned magic, multiboot_tag* tag);
        static void SystemInit(void* context);

        struct MultibootHeader
        {
            multiboot_uint32_t magic;
            multiboot_uint32_t architecture;
            multiboot_uint32_t header_size;
            multiboot_uint32_t checksum;
    
            multiboot_uint16_t information_request_type;
            multiboot_uint16_t information_request_flags;
            multiboot_uint32_t information_request_size;
            multiboot_uint32_t information_request_module;
            multiboot_uint32_t information_request_meminfo;
            multiboot_uint32_t information_request_bootdev;
            multiboot_uint32_t information_request_memory;
            multiboot_uint32_t information_request_elf;

            multiboot_uint16_t end_type;
            multiboot_uint16_t end_flags;
            multiboot_uint32_t end_size;
        };

        static volatile void* m_initialStack[1024] __attribute__((aligned(8)));

        static MultibootHeader m_multibootHeader
            __attribute__((section(".multiboot"), aligned(MULTIBOOT_HEADER_ALIGN)));

        static multiboot_tag* m_multibootInfo;
    };
}