/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization
*   Desktop Kernel Core Component
**********************************************************/
#include <sync.h>
using namespace Kernel;


///
/// \brief Sleep for specified number of milliseconds.
///
/// \param time : Time to sleep, in milliseconds.
///
void Kernel::Sleep(long long time)
{
    Timer::Create("", time)->Wait();
}