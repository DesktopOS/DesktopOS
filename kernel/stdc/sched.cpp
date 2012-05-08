/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   POSIX scheduler support
*   Desktop Kernel Core Component
**********************************************************/
#include <process.h>
#include <sched.h>
using namespace Kernel;

int sched_yield()
{
    Scheduler::Yield();
    return 0;
}