/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel interoperability and stubs
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

extern void *__executable_start Weak;

namespace Muon::Kernel {

extern "C" void __assert_fail(const char *expr, const char *file, int line, const char *func)
{
    DbgPrintf("Assertion failed: %s (%s: %s: %d)\n", expr, file, func, line);
    Panic("Assertion failure");
}


extern "C" int __cxa_atexit(void (*func)(void *), void *arg, void *dso)
{
    return 0;
}


extern "C" _Noreturn void abort(void)
{
    Panic("Abort");
}


extern "C" int dladdr(const void *addr, Dl_info *info)
{
    memset(info, 0, sizeof(*info));
    return 0;
}


extern "C" int dl_iterate_phdr(int (*callback) (struct dl_phdr_info *info, size_t size, void *data),
                               void *data)
{
    struct dl_phdr_info info = {};
    info.dlpi_name = "Muon Kernel";
    const ElfEhdr *ehdr = reinterpret_cast<ElfEhdr *>(&__executable_start);
    info.dlpi_phdr = reinterpret_cast<const Elf64_Phdr *>(AddPtr(&__executable_start, ehdr->e_phoff));
    info.dlpi_phnum = ehdr->e_phnum;

    return callback(&info, sizeof(info), data);
}


extern "C" time_t time(time_t *tloc)
{
    time_t now = {};
    if (tloc)
    {
        *tloc = now;
    }

    return now;
}
}
