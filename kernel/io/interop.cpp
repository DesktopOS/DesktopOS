/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel interoperability and stubs
*   Muon Kernel Core Component
**********************************************************/
#include <private/io.h>

namespace Muon::Kernel {


extern "C" int dladdr(const void *addr, Dl_info *info)
{
    memset(info, 0, sizeof(*info));
    return 0;
}


extern "C" int dl_iterate_phdr(int (*callback) (struct dl_phdr_info *info, size_t size, void *data),
                               void *data)
{
    int value = 0;

    Lock::Region lock(ModulesLock, Lock::Access::Shared);

    for (auto elf = Modules.begin(); elf != Modules.end(); ++elf)
    {
        struct dl_phdr_info info = {};

        //
        // All modules except the kernel need to supply a base address in order to fix up the
        // GNU_EH_FRAME address.
        //
        if (elf != Modules.begin())
        {
            info.dlpi_addr = reinterpret_cast<ElfW(Addr)>(elf->Base());
        }

        info.dlpi_name = elf->Name();
        info.dlpi_phdr = elf->Phdr(0);
        info.dlpi_phnum = elf->Ehdr()->e_phnum;

        value = callback(&info, sizeof(info), data);
        if (value)
        {
            return value;
        }
    }

    return value;
}
}
