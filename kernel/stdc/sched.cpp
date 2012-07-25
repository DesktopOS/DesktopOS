#include <process.h>
#include <sched.h>
using namespace Kernel;

int sched_yield()
{
    Scheduler::Yield();
    return 0;
}