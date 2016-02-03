/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Muon Kernel Core Component
**********************************************************/
#include <cstring>
#include <internal/debug.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <internal/runtime.h>
#include <private/boot.h>
#include <muon/debug.h>
#include <muon/types.h>

char **__environ;

namespace Muon::Kernel {

struct MultibootHeader
{
    multiboot_uint32_t magic;
    multiboot_uint32_t architecture;
    multiboot_uint32_t header_size;
    multiboot_uint32_t checksum;

    multiboot_uint16_t information_request_type;
    multiboot_uint16_t information_request_flags;
    multiboot_uint32_t information_request_size;
    multiboot_uint32_t mbi_tag_types[6];

    multiboot_uint16_t end_type;
    multiboot_uint16_t end_flags;
    multiboot_uint32_t end_size;
} Packed(4);

static const MultibootHeader multibootHeader Section(".multiboot", MULTIBOOT_HEADER_ALIGN) Used =
{
    // Header
    MULTIBOOT2_HEADER_MAGIC,
    MULTIBOOT_ARCHITECTURE_I386,
    sizeof(multibootHeader),

    // Checksum
    -static_cast<multiboot_uint32_t>(
        MULTIBOOT2_HEADER_MAGIC + MULTIBOOT_ARCHITECTURE_I386 + sizeof(multibootHeader)),

    // Information request
    MULTIBOOT_HEADER_TAG_INFORMATION_REQUEST,
    0,                                          // Flags
    28,                                         // Size
    {
        MULTIBOOT_TAG_TYPE_MODULE,
        MULTIBOOT_TAG_TYPE_BASIC_MEMINFO,
        MULTIBOOT_TAG_TYPE_BOOTDEV,
        MULTIBOOT_TAG_TYPE_MMAP,
        MULTIBOOT_TAG_TYPE_ELF_SECTIONS,
        0
    },

    // End
    MULTIBOOT_HEADER_TAG_END,
    0,                                          // Flags
    8                                           // Size
};

static multiboot_tag *multibootInfo;

static void ParseMemoryMap()
{
    // The first tag-sized structure is simply a header, which we can skip.
    for (auto tag = multibootInfo + 1;
         tag->type != MULTIBOOT_TAG_TYPE_END;
         tag = AddPtr(tag, (tag->size + 7) & ~7))
    {
        switch (tag->type)
        {
        case MULTIBOOT_TAG_TYPE_MMAP:
            {
                auto mmap = reinterpret_cast<multiboot_tag_mmap *>(tag);
                for (auto entry = reinterpret_cast<multiboot_mmap_entry *>(mmap->entries);
                     entry < reinterpret_cast<multiboot_mmap_entry *>(AddPtr(mmap, mmap->size));
                     entry = AddPtr(entry, mmap->entry_size))
                {
                    DbgPrintf("Base %p, length %llx, type %x", entry->addr, entry->len, entry->type);

                    if (entry->type != MULTIBOOT_MEMORY_AVAILABLE)
                    {
                        ReservePhysicalMemory(entry->addr, entry->len);
                    }
                }
            }
        }
    }

    // Mark the framebuffer as reserved.
    ReservePhysicalMemory(0xb8000, 0x1000);

    // The multiboot memory map does not mark the loaded ELF modules as used.
    // Reserve the region from 0x100000 to 0x800000.
    ReservePhysicalMemory(0x100000, 0x700000);
}

static void ParseMultibootInfo(multiboot_tag *multiboot)
{
    multibootInfo = multiboot;

    // The first tag-sized structure is simply a header, which we can skip.
    for (auto tag = multibootInfo + 1;
         tag->type != MULTIBOOT_TAG_TYPE_END;
         tag = AddPtr(tag, (tag->size + 7) & ~7))
    {
        switch (tag->type)
        {
        case MULTIBOOT_TAG_TYPE_BASIC_MEMINFO:
            {
                auto meminfo = reinterpret_cast<multiboot_tag_basic_meminfo *>(tag);

                // The meminfo structure reports sizes in KB.
                TotalPageCount = (meminfo->mem_lower + meminfo->mem_upper) * 1024;
                FreePageCount = TotalPageCount;
                break;
            }

        case MULTIBOOT_TAG_TYPE_ELF_SECTIONS:
            {
                auto sections = reinterpret_cast<multiboot_tag_elf_sections*>(tag);

                // Iterate through all sections to find .strtab and .symtab.
                for (multiboot_uint32_t i = 0; i < sections->num; i++)
                {
                    auto section = reinterpret_cast<ElfShdr *>(
                        sections->sections + sections->entsize * i);

                    if (section->sh_type == SHT_SYMTAB)
                    {
                        //
                        // .symtab is the only section of type SHT_SYMTAB in the kernel.
                        //
                        // This section offset is given as a physical address offset instead of
                        // virtual, so convert it to a virtual address.
                        //
                        KernelSymtab = reinterpret_cast<ElfSym *>(
                            AddPtr(GetBaseKernelAddressSpace(), section->sh_addr));

                        KernelSymtabSize = section->sh_size;
                    }
                    else if ((section->sh_type == SHT_STRTAB) && (i != sections->shndx))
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
                        KernelStrtab = reinterpret_cast<char *>(
                            AddPtr(GetBaseKernelAddressSpace(), section->sh_addr));
                    }
                }

                break;
            }
        }
    }
}

void Startup(multiboot_uint32_t magic, multiboot_tag *multiboot)
{
    DebugInitialize();
    DbgPrintf("magic=%x, multiboot=%p", magic, multiboot);

    if (magic != 0x36d76289)
    {
        Panic("Muon must be loaded by a Multiboot2-compliant boot loader");
    }

    ParseMultibootInfo(multiboot);

    if ((GetTotalPageCount() * PageSize) < 0x1000000)
    {
        Panic("Muon requires at least 16 MB of memory");
    }

    ParseMemoryMap();
    Panic("DONE");
}
}
