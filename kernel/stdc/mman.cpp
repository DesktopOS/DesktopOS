#include <errno.h>
#include <memory.h>
#include <sys/mman.h>
using namespace Kernel;


void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off) throw()
{
    void* ret = nullptr;

    if (len)
    {
        ret = Memory::AllocateKernelVirtual(len,
                                             Memory::Permissions::Read | Memory::Permissions::Write,
                                             Memory::KernelVirtualFlags::LargePages,
                                             addr);
    }

    DbgPrintf("mmap addr=%x, len=%x, ret=%x", addr, len, ret);
    return ret;
}

int munmap(void *addr, size_t len) throw()
{
    /// \todo Implement.
    //return FreeVirtualMemory(addr, len);
    DbgPrintf("munmap addr=%x, len=%x", addr, len);
    return EINVAL;
}