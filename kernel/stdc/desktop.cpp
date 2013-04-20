#include <kernel.h>
#include <stdlib.h>

const char* __uclibc_progname = "Desktop";

extern "C"
void abort() throw()
{
    Kernel::Panic("Execution has been aborted");
}

extern "C"
void __assert_func(
    const char* file,
    int line,
    const char* func,
    const char* failedexpr)
{
    DbgPrintf("assertion \"%s\" failed: file \"%s\", line %d%s%s", failedexpr, file, line,
       func ? ", function: " : "", func ? func : "");

    abort();
}

extern "C"
__off_t lseek (int __fd, __off_t __offset, int __whence)
{
    Kernel::Panic("lseek");
}

extern "C"
size_t read(int fildes, void *buf, size_t nbytes)
{
    Kernel::Panic("read");
}

extern "C"
time_t time(time_t *t) throw()
{
    Kernel::Panic("time");
}

extern "C"
ssize_t write (int __fd, __const void *__buf, size_t __n)
{
    Kernel::Panic("write");
}