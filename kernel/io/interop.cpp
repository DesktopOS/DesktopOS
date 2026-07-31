/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace Desktop::Kernel
{

    ObjectRef Console;

    extern "C" int dladdr(const void *addr, Dl_info *info)
    {
        memset(info, 0, sizeof(*info));
        return 0;
    }

    extern "C" int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *info, size_t size, void *data),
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

    extern "C" int ioctl(int fd, int cmd, ...)
    {
        std::va_list args;
        va_start(args, cmd);

        int ret = -1;

        switch (cmd)
        {
        case TIOCGWINSZ:
            if ((fd >= 0) && (fd <= 2))
            {
                struct winsize *wsz = va_arg(args, struct winsize *);
                wsz->ws_row = 25;
                wsz->ws_col = 80;
                ret = 0;
            }

            break;
        }

        va_end(args);
        return ret;
    }

    extern "C" ssize_t writev(int fd, const struct iovec *iov, int iovcnt)
    {
        size_t written = 0;
        for (auto i = 0; i < iovcnt; ++i)
        {
            written += Console->Write(reinterpret_cast<char *>(iov[i].iov_base), iov[i].iov_len);
        }

        return static_cast<ssize_t>(written);
    }
}
