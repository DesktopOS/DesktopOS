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

int Scheduler::m_lock = 0;
bool Scheduler::m_missedSwitch = false;
int Scheduler::RemainingQuantum = 1;
std::deque<Thread*>* Scheduler::RunQueue[19];
std::multimap<Object*, Thread*>* Scheduler::Waits;


///
/// \brief Initialize scheduler structures.
///
void Scheduler::Initialize()
{
    for (int i = 0; i < COUNTOF(RunQueue); i++)
    {
        RunQueue[i] = new std::deque<Thread*>();
    }

    Waits = new std::multimap<Object*, Thread*>();
}

///
/// \brief Schedule a thread for execution.
///
/// Finds the highest priority thread to schedule based on current contents of
/// the run queues. Switches the current process and current thread, moves
/// previous thread to the back of its run queue, and returns the stack of the
/// new thread.
///
/// \param stack    : Current thread stack.
///
/// \return New thread stack.
/// 
char* Scheduler::ScheduleThread(char* stack)
{
    Interrupts::Disable();
    if (m_lock > 0)
    {
        m_missedSwitch = true;
        Interrupts::Enable();
        return stack;
    }

    Lock lock(m_lock);
    Interrupts::Enable();
    m_missedSwitch = false;

    if (ProcessManager::CurrentThread)
    {
        ProcessManager::CurrentThread->m_kernelStackPointer = stack;
    }

    RemainingQuantum = 2;

    for (int i = COUNTOF(RunQueue) - 1; i >= 0; i--)
    {
        if (RunQueue[i]->empty())
        {
            continue;
        }

        if (ProcessManager::CurrentThread)
        {
            ProcessManager::CurrentThread->m_state = Thread::State::Ready;
        }

        Process* oldProcess = ProcessManager::CurrentProcess;
        ProcessManager::CurrentThread = RunQueue[i]->front();
        ProcessManager::CurrentProcess = ProcessManager::CurrentThread->GetProcess().get();
        RunQueue[i]->pop_front();

        if (!ProcessManager::CurrentProcess->IsSystem() &&
            (oldProcess != ProcessManager::CurrentProcess))
        {
            SwitchProcess();
        }

        SwitchThread();
        ProcessManager::CurrentThread->m_state = Thread::State::Running;
        RunQueue[i]->push_back(ProcessManager::CurrentThread);

        return ProcessManager::CurrentThread->m_kernelStackPointer;
    }

    Panic("System idle thread missing");
}

///
/// \brief Handle timer interrupt.
///
/// Schedules a new thread if the current thread's quantum has expired.
///
/// \param stack    : Current thread stack.
///
/// \return New thread stack.
///
char* Scheduler::TimerHandler(char* stack)
{
    if (AtomicDecrement(RemainingQuantum) <= 0)
    {
        return ScheduleThread(stack);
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
    Lock lock(Scheduler::m_lock);
    auto threads = Waits->equal_range(object.get());

    auto it = threads.first;
    for (unsigned awakened = 0; awakened < numThreads, it != threads.second; ++it, ++numThreads)
    {
        (*it).second->EndWait((*it).first);
    }

    Waits->erase(threads.first, it);
}