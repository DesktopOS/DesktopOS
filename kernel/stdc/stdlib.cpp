#include <kernel.h>
#include <stdlib.h>

extern "C"
void abort()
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
    abort();
}