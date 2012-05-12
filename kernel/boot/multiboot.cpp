/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Multiboot2 support
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <boot.h>
#include <debug.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;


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

MultibootHeader multibootHeader __attribute__((section(".multiboot"), aligned(MULTIBOOT_HEADER_ALIGN))) =
{
    // Header
    MULTIBOOT2_HEADER_MAGIC,
    MULTIBOOT_ARCHITECTURE_I386,
    sizeof(MultibootHeader),
    -static_cast<multiboot_uint32_t>(MULTIBOOT2_HEADER_MAGIC + MULTIBOOT_ARCHITECTURE_I386 + sizeof(MultibootHeader)), // Checksum

    // Information request
    MULTIBOOT_HEADER_TAG_INFORMATION_REQUEST,
    0,                                          // Flags
    28,                                         // Size
    MULTIBOOT_TAG_TYPE_MODULE,
    MULTIBOOT_TAG_TYPE_BASIC_MEMINFO,
    MULTIBOOT_TAG_TYPE_BOOTDEV,
    MULTIBOOT_TAG_TYPE_MMAP,
    MULTIBOOT_TAG_TYPE_ELF_SECTIONS,

    // End
    MULTIBOOT_HEADER_TAG_END,
    0,                                          // Flags
    8                                           // Size
};


void Boot::ParseMultibootInfo(multiboot_tag* tag)
{
    for (tag = tag + 1;
         tag->type != MULTIBOOT_TAG_TYPE_END;
         tag = reinterpret_cast<multiboot_tag*>(reinterpret_cast<char*>(tag) + ((tag->size + 7) & ~7)))
    {
        switch (tag->type)
        {
        case MULTIBOOT_TAG_TYPE_BASIC_MEMINFO:
            {
                auto meminfo = reinterpret_cast<multiboot_tag_basic_meminfo*>(tag);

                // The meminfo structure reports sizes in KB.
                Memory::m_totalPhysical = (meminfo->mem_lower + meminfo->mem_upper) * 1024;
                break;
            }

        case MULTIBOOT_TAG_TYPE_ELF_SECTIONS:
            {
                auto sections = reinterpret_cast<multiboot_tag_elf_sections*>(tag);
                for (multiboot_uint32_t i = 0; i < sections->num; i++)
                {
                    auto section = reinterpret_cast<ElfSection*>(sections->sections + sections->entsize * i);
                    DbgPrintf("Section %u: addr=%x, offset=%x, flags=%x, info=%x, type=%x", i, section->addr, section->offset, section->flags, section->info, section->type);
                    if (section->type == ElfSection::Type::SHT_SYMTAB)
                    {
                        Loader::m_kernelSymtab = reinterpret_cast<ElfSymbol*>(
                            reinterpret_cast<char*>(ArchSpecific::GetBaseKernelAddressSpace()) +
                            section->offset);

                        Loader::m_kernelSymtabSize = section->size;
                    }
                    else if ((section->type == ElfSection::Type::SHT_STRTAB) && (i != sections->shndx))
                    {
                        Loader::m_kernelStrtab = reinterpret_cast<char*>(
                            ArchSpecific::GetBaseKernelAddressSpace()) + section->offset;
                    }
                }
                break;
            }
        }
    }
}