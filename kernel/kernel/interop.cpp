/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel interoperability and stubs
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

extern "C" int __cxa_atexit(void (*func)(void *), void *arg, void *dso)
{
    return 0;
}
