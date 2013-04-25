/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Multiboot2 support
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <boot.h>
#include <io.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;


Boot::MultibootHeader Boot::m_multibootHeader =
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

multiboot_tag* Boot::m_multibootInfo = nullptr;


///
/// \brief Initialize boot-critical drivers specified by the Multiboot loader.
///
void Boot::LoadBootDrivers()
{
    // The first tag-sized structure is simply a header, which we can skip.
    for (multiboot_tag* tag = m_multibootInfo + 1;
         tag->type != MULTIBOOT_TAG_TYPE_END;
         tag = reinterpret_cast<multiboot_tag*>(
            reinterpret_cast<char*>(tag) + ((tag->size + 7) & ~7)))
    {
        if (tag->type == MULTIBOOT_TAG_TYPE_MODULE)
        {
            auto module = reinterpret_cast<multiboot_tag_module*>(tag);

            if (!strcmp(module->cmdline, "BootDriverRanking"))
            {
                DriverDatabase::ParseConfiguration(reinterpret_cast<char*>(
                    Memory::GetBaseKernelAddressSpace()) + module->mod_start);
            }
            else
            {
                Driver::Create(module->cmdline,
                               0,
                               reinterpret_cast<void*>(reinterpret_cast<char*>(
                               Memory::GetBaseKernelAddressSpace()) + module->mod_start));
            }
        }
    }
}

///
/// \brief Parse Multiboot2 memory structures.
///
/// Sets up physical memory structures based on information passed in by the
/// Multiboot2 loader.
///
void Boot::ParseMemoryMap()
{
    // The first tag-sized structure is simply a header, which we can skip.
    for (auto tag = m_multibootInfo + 1;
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
                Memory::m_freePhysical = Memory::m_totalPhysical.load();
                break;
            }

        case MULTIBOOT_TAG_TYPE_MMAP:
            {
                auto mmap = reinterpret_cast<multiboot_tag_mmap*>(tag);
                for (auto e = reinterpret_cast<char*>(mmap->entries);
                     e < (reinterpret_cast<char*>(mmap) + mmap->size);
                     e += mmap->entry_size)
                {
                    auto entry = reinterpret_cast<multiboot_mmap_entry*>(e);

                    if (entry->type != MULTIBOOT_MEMORY_AVAILABLE)
                    {
                        Memory::ReservePhysical(reinterpret_cast<void*>(entry->addr),
                                                static_cast<size_t>(entry->len));
                    }
                }
            }
        }
    }

    //
    // The multiboot memory map does not mark the loaded ELF modules as used.
    // Reserve the region from 0x100000 to 0x800000.
    //
    Memory::ReservePhysical(reinterpret_cast<void*>(0x100000), 0x700000);
}

///
/// \brief Parse Multiboot2 structures.
///
/// Sets up kernel ELF information based on the tag structures passed in by the
/// Multiboot2 loader.
///
void Boot::ParseMultibootInfo()
{
    // The first tag-sized structure is simply a header, which we can skip.
    for (auto tag = m_multibootInfo + 1;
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

        case MULTIBOOT_TAG_TYPE_MMAP:
            {
                auto mmap = reinterpret_cast<multiboot_tag_mmap*>(tag);
                for (auto e = reinterpret_cast<char*>(mmap->entries);
                     e < (reinterpret_cast<char*>(mmap) + mmap->size);
                     e += mmap->entry_size)
                {
                    auto entry = reinterpret_cast<multiboot_mmap_entry*>(e);
                    DbgPrintf("Base %x, length %x, type %x", (unsigned)entry->addr, (unsigned)entry->len, entry->type);
                }
            }

        case MULTIBOOT_TAG_TYPE_ELF_SECTIONS:
            {
                auto sections = reinterpret_cast<multiboot_tag_elf_sections*>(tag);

                // Iterate through all sections to find .strtab and .symtab.
                for (multiboot_uint32_t i = 0; i < sections->num; i++)
                {
                    auto section = reinterpret_cast<ElfSection*>(sections->sections + sections->entsize * i);

                    if (section->type == ElfSection::Type::SHT_SYMTAB)
                    {
                        //
                        // .symtab is the only section of type SHT_SYMTAB in the kernel.
                        //
                        // This section offset is given as a physical address offset instead of
                        // virtual, so convert it to a virtual address.
                        //
                        Loader::m_kernelSymtab = reinterpret_cast<ElfSymbol*>(
                            reinterpret_cast<char*>(Memory::GetBaseKernelAddressSpace()) +
                            section->addr);

                        Loader::m_kernelSymtabSize = section->size;
                    }
                    else if ((section->type == ElfSection::Type::SHT_STRTAB) && (i != sections->shndx))
                    {
                        //
                        // There are two sections of type SHT_STRTAB: .shstrtab and .strtab.
                        // .shstrtab contains section names, which we are not interested in. shndx
                        // contains the index of this section, so by elimination we know that the
                        // SHT_STRTAB section with an index other than shndx is .strtab.
                        //
                        // This section offset is given as a physical address offset instead of
                        // virtual, so convert it to a virtual address.
                        //
                        Loader::m_kernelStrtab = reinterpret_cast<char*>(
                            Memory::GetBaseKernelAddressSpace()) + section->addr;
                    }
                }

                break;
            }
        }
    }
}