#include <errno.h>
#include <memory.h>
#include <sys/mman.h>
using namespace Kernel;


void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off) throw()
{
    if (len)
    {
        return Memory::AllocateKernelVirtual(len,
                                             Memory::Permissions::Read | Memory::Permissions::Write,
                                             Memory::KernelVirtualFlags::LargePages,
                                             addr);
    }

    return 0;
}

int munmap(void *addr, size_t len) throw()
{
    /// \todo Implement.
    //return FreeVirtualMemory(addr, len);
    DbgPrintf("munmap addr=%x, len=%x", addr, len);
    return EINVAL;
}