/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/boot.h>

char **__environ;

namespace Desktop::Kernel::Boot
{

    struct MultibootHeader
    {
        multiboot_uint32_t Magic;
        multiboot_uint32_t Architecture;
        multiboot_uint32_t Size;
        multiboot_uint32_t Checksum;

        struct
        {
            multiboot_uint16_t Type;
            multiboot_uint16_t Flags;
            multiboot_uint32_t Size;
            multiboot_uint32_t TagTypes[4];
        } Information;

        struct
        {
            multiboot_uint16_t Type;
            multiboot_uint16_t Flags;
            multiboot_uint32_t Size;
        } End;
    } Packed(4);

    static const multiboot_tag *Multiboot;
    static size_t MultibootSize;

    static const MultibootHeader multibootHeader Section(".multiboot", MULTIBOOT_HEADER_ALIGN) Used =
        {
            .Magic = MULTIBOOT2_HEADER_MAGIC,
            .Architecture = MULTIBOOT_ARCHITECTURE_I386,
            .Size = sizeof(multibootHeader),
            .Checksum = -static_cast<multiboot_uint32_t>(
                MULTIBOOT2_HEADER_MAGIC + MULTIBOOT_ARCHITECTURE_I386 + sizeof(multibootHeader)),

            .Information.Type = MULTIBOOT_HEADER_TAG_INFORMATION_REQUEST,
            .Information.Size = sizeof(MultibootHeader::Information),
            .Information.TagTypes =
                {
                    MULTIBOOT_TAG_TYPE_MODULE,
                    MULTIBOOT_TAG_TYPE_BOOTDEV,
                    MULTIBOOT_TAG_TYPE_MMAP,
                    MULTIBOOT_TAG_TYPE_END},

            .End.Type = MULTIBOOT_HEADER_TAG_END,
            .End.Size = sizeof(MultibootHeader::End)};

    static_assert(countof(multibootHeader.Information.TagTypes) % 2 == 0, "Even number of tag types required (null is acceptable)");

    static void ParseMultibootMmap(const multiboot_tag_mmap *mmap);

    static void MarkDriverPages()
    {
        //
        // The first tag-sized structure is a header.
        //
        for (auto tag = Multiboot + 1;
             tag->type != MULTIBOOT_TAG_TYPE_END;
             tag = AddPtr(tag, AlignUp(tag->size, MULTIBOOT_TAG_ALIGN)))
        {
            if (tag->type != MULTIBOOT_TAG_TYPE_MODULE)
            {
                continue;
            }

            auto module = reinterpret_cast<const multiboot_tag_module *>(tag);
            DbgPrintf("Marking driver '%s' at %p, size %x", module->cmdline, module->mod_start, module->mod_end - module->mod_start);
            MarkPageRangeInUse(module->mod_start, module->mod_end - module->mod_start);
        }
    }

    static void MarkKernelPages()
    {
        for (int i = 0; i < KernelExecutable.Ehdr()->e_phnum; ++i)
        {
            auto phdr = KernelExecutable.Phdr(i);
            if (phdr->p_type == PT_LOAD)
            {
                if (phdr->p_paddr % PageSize)
                {
                    Panic("The Desktop kernel is corrupt");
                }

                MarkPageRangeInUse(phdr->p_paddr, phdr->p_memsz);
            }
        }
    }

    static void ParseMultibootInfo()
    {
        //
        // The first tag-sized structure is a header.
        //
        const multiboot_tag *tag;
        for (tag = Multiboot + 1;
             tag->type != MULTIBOOT_TAG_TYPE_END;
             tag = AddPtr(tag, AlignUp(tag->size, MULTIBOOT_TAG_ALIGN)))
        {
            switch (tag->type)
            {
            case MULTIBOOT_TAG_TYPE_MMAP:
                ParseMultibootMmap(reinterpret_cast<const multiboot_tag_mmap *>(tag));
                break;
            }
        }

        MultibootSize =
            reinterpret_cast<uintptr_t>(tag) + sizeof(*tag) - reinterpret_cast<uintptr_t>(Multiboot);
    }

    static void ParseMultibootMmap(const multiboot_tag_mmap *mmap)
    {
        multiboot_uint64_t highestAvailable = 0;
        multiboot_uint64_t topOfRange = 0;

        for (auto entry = reinterpret_cast<const multiboot_mmap_entry *>(mmap->entries);
             entry < reinterpret_cast<const multiboot_mmap_entry *>(AddPtr(mmap, mmap->size));
             entry = AddPtr(entry, mmap->entry_size))
        {
            if (entry->type == MULTIBOOT_MEMORY_AVAILABLE)
            {
                highestAvailable = std::max(highestAvailable, entry->addr + entry->len);
                if (entry->addr == 0x100000)
                {
                    topOfRange = entry->addr + entry->len;
                }
            }

#ifdef DBG
            const char *type = "Unknown";
            switch (entry->type)
            {
            case MULTIBOOT_MEMORY_AVAILABLE:
                type = "Available";
                break;

            case MULTIBOOT_MEMORY_RESERVED:
                type = "Reserved";
                break;

            case MULTIBOOT_MEMORY_ACPI_RECLAIMABLE:
                type = "Reclaimable";
                break;

            case MULTIBOOT_MEMORY_NVS:
                type = "Non-volatile storage";
                break;

            case MULTIBOOT_MEMORY_BADRAM:
                type = "Bad";
                break;
            }

            DbgPrintf("%p-%p (%llu KB) %s", entry->addr, entry->addr + entry->len, entry->len / 0x400, type);
#endif
        }

        InitializePageDatabase(highestAvailable, topOfRange);

        for (auto entry = reinterpret_cast<const multiboot_mmap_entry *>(mmap->entries);
             entry < reinterpret_cast<const multiboot_mmap_entry *>(AddPtr(mmap, mmap->size));
             entry = AddPtr(entry, mmap->entry_size))
        {
            switch (entry->type)
            {
            case MULTIBOOT_MEMORY_AVAILABLE:
                MarkPageRangeFree(entry->addr, entry->len);
                break;

            case MULTIBOOT_MEMORY_RESERVED:
            case MULTIBOOT_MEMORY_ACPI_RECLAIMABLE:
            case MULTIBOOT_MEMORY_NVS:
            case MULTIBOOT_MEMORY_BADRAM:
                //
                // These ranges remain reserved, as configured by InitializePageDatabase.
                //
                break;
            }
        }
    }

    int InitializationThread(void *context)
    {
        //
        // After switching to the new page tables, the existing multiboot mapping may no longer be
        // valid.
        //
        Multiboot = reinterpret_cast<multiboot_tag *>(MapIoSpace(VirtualAddressToPhysical(Multiboot),
                                                                 MultibootSize,
                                                                 MemoryPermissions::Read));

        //
        // The first tag-sized structure is a header.
        //
        for (auto tag = Multiboot + 1;
             tag->type != MULTIBOOT_TAG_TYPE_END;
             tag = AddPtr(tag, AlignUp(tag->size, MULTIBOOT_TAG_ALIGN)))
        {
            if (tag->type != MULTIBOOT_TAG_TYPE_MODULE)
            {
                continue;
            }

            auto module = reinterpret_cast<const multiboot_tag_module *>(tag);
            void *address = MapIoSpace(module->mod_start,
                                       module->mod_end - module->mod_start,
                                       MemoryPermissions::Read);

            if (!strcmp(module->cmdline, "DriverDatabase"))
            {
                InitializeDriverDatabase(reinterpret_cast<char *>(address));
            }
            else
            {
                Driver::Load(module->cmdline, address);
            }

            //
            // Unmap the image mapping created by the boot loader and free the backing pages.
            //
            UnmapIoSpace(address, module->mod_end - module->mod_start);
            MarkPageRangeFree(module->mod_start,
                              AlignUp(module->mod_end - module->mod_start, PageSize));
        }

        //
        // Unmap the multiboot structure. The boot loader may have placed this structure within an
        // already in-use page, so it is not safe to free the physical pages.
        //
        UnmapIoSpace(const_cast<multiboot_tag *>(Multiboot), MultibootSize);

        //
        // Open the console device.
        //
        InitializeConsole();
        printf("Desktop Operating System\n");
        printf("Copyright (C) Andrew Harper\n\n");

        //
        // Start additional processors.
        //
        InitializeProcessors();

        auto color = Color::BrightWhite;
        Console->SetAttribute("Device.ForegroundColor", &color, sizeof(color));
        DbgPrintf("Desktop has booted");

        for (int i = 0; i < 6; ++i)
        {
            switch (i % 3)
            {
            case 0:
                color = Color::Green;
                break;

            case 1:
                color = Color::Red;
                break;

            case 2:
                color = Color::Blue;
                break;
            }

            Console->SetAttribute("Device.BackgroundColor", &color, sizeof(color));
            CursorPosition position = {20, 10};
            Console->SetAttribute("Device.CursorPosition", &position, sizeof(position));
            printf(" System boot complete \n");
            Sleep(500000);
        }

        auto Power = Object::Open("/System/Devices/Acpi/Power");
        Power->SetAttribute("Device.Shutdown");
    }

    void Startup(multiboot_uint32_t magic, const multiboot_tag *multiboot)
    {
        Multiboot = multiboot;

        InitializeExceptionHandling();
        InitializeDebugging();

        DbgPrintf("magic=%x, multiboot=%p", magic, multiboot);
        if (magic != 0x36d76289)
        {
            Panic("Desktop must be loaded by a Multiboot2-compliant boot loader");
        }

        ParseMultibootInfo();
        MarkKernelPages();
        MarkDriverPages();
        InitializeMemory();
        InitializeIo();
        InitializeKernel();
        InitializeObjectManager();

        //
        // The process manager starts the system initialization thread and does not return.
        //
        InitializeProcessManager();
    }
}
