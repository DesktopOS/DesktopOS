/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel interoperability and stubs
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>


namespace Muon::Kernel {

extern "C" Export void __assert_fail(const char *expr, const char *file, int line, const char *func)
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


extern "C" int nanosleep(const struct timespec *req, struct timespec *rem)
{
    return 0;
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
