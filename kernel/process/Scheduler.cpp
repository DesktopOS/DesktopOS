/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Scheduler
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <process.h>
using namespace Kernel;

const int Scheduler::EndWaitBoost;
const int Scheduler::MaxPriority;
std::list<Timer*>* Scheduler::m_timers;
int Scheduler::m_remainingQuantum = 1;
std::deque<Thread*>* Scheduler::m_runQueue[MaxPriority];
std::multimap<Object*, Thread*>* Scheduler::m_waits;


///
/// \brief Initialize scheduler structures.
///
void Scheduler::Initialize()
{
    for (int i = 0; i < COUNTOF(m_runQueue); i++)
    {
        m_runQueue[i] = new std::deque<Thread*>();
    }

    m_timers = new std::list<Timer*>();
    m_waits = new std::multimap<Object*, Thread*>();
}

///
/// \brief Schedule a thread for execution.
///
/// Finds the highest priority thread to schedule based on current contents of
/// the run queues. Switches the current process and current thread, moves
/// previous thread to the back of its run queue, and returns the stack of the
/// new thread. Executes with interrupts disabled.
///
/// \param stack    : Current thread stack.
///
/// \return New thread stack.
/// 
char* Scheduler::ScheduleThread(char* stack)
{
    if (ProcessManager::CurrentThread)
    {
        ProcessManager::CurrentThread->m_kernelStackPointer = stack;
    }

    m_remainingQuantum = 2;

    for (int i = COUNTOF(m_runQueue) - 1; i >= 0; i--)
    {
        if (m_runQueue[i]->empty())
        {
            continue;
        }

        if (ProcessManager::CurrentThread)
        {
            ProcessManager::CurrentThread->m_state = Thread::State::Ready;
        }

        Process* oldProcess = ProcessManager::CurrentProcess;
        ProcessManager::CurrentThread = m_runQueue[i]->front();
        ProcessManager::CurrentProcess = ProcessManager::CurrentThread->GetProcess().get();
        m_runQueue[i]->pop_front();

        if (!ProcessManager::CurrentProcess->IsSystem() &&
            (oldProcess != ProcessManager::CurrentProcess))
        {
            SwitchProcess();
        }

        SwitchThread();
        ProcessManager::CurrentThread->m_state = Thread::State::Running;
        m_runQueue[i]->push_back(ProcessManager::CurrentThread);

        return ProcessManager::CurrentThread->m_kernelStackPointer;
    }

    Panic("System idle thread missing");
}

///
/// \brief Handle timer interrupt.
///
/// Services outstanding timers, and schedules a new thread if the current
/// thread's quantum has expired. Executes with interrupts disabled.
///
/// \param stack    : Current thread stack.
///
/// \return New thread stack.
///
char* Scheduler::TimerHandler(char* stack)
{
    //
    // Process all outstanding times. Decrement their remaining times, and wake
    // waiting threads and remove from the list if they have expired.
    //
    for (auto it = m_timers->begin(); it != m_timers->end();)
    {
        if ((*it)->DecrementTime(10))
        {
            // The timer has expired, so remove it from the list.
            auto deleteIt = it;
            ++it;
            m_timers->erase(deleteIt);
        }
        else
        {
            ++it;
        }
    }

    if (--m_remainingQuantum <= 0)
    {
        auto newStack = ScheduleThread(stack);
        return newStack;
    }
    else
    {
        return stack;
    }
}

///
/// \brief Wake any threads that were waiting on the specified object.
///
/// \param object       : Object being signalled.
/// \param numThreads   : Maximum number of threads to wake, -1 for all.
///
void Scheduler::WakeThreads(ObjectRAII object, unsigned numThreads)
{
    int highestPriority = -1;

    {
        DisabledInterruptsRegion dir;
        auto threads = m_waits->equal_range(object.get());

        auto it = threads.first;
        for (unsigned awakened = 0;
             (awakened < numThreads) && (it != threads.second);
             ++it, ++numThreads)
        {
            // EndWait will close the object.
            highestPriority = std::max((*it).second->EndWait((*it).first), highestPriority);
        }

        m_waits->erase(threads.first, it);
    }

    //
    // If at least one of the threads awakened is now at an equal or greater
    // priority than the current thread, yield to prevent starvation.
    //
    if ((highestPriority >= ProcessManager::CurrentThread->GetAbsolutePriority()) &&
        Interrupts::GetStatus())
    {
        Yield();
    }
}

void Scheduler::Yield()
{
    
}
