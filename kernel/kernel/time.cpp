/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Time support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

time_t time(time_t *tloc)
{
    time_t now = {};
    if (tloc)
    {
        *tloc = now;
    }

    return now;
}
