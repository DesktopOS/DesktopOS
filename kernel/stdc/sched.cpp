#include <process.h>
#include <sched.h>
using namespace Kernel;

int sched_yield() throw()
{
    Scheduler::Yield();
    return 0;
}