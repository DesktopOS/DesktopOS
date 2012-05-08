/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Scheduler
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <debug.h>
#include <process.h>
using namespace Kernel;

Lock::Token Scheduler::GlobalLock;
int Scheduler::RemainingQuantum = 1;
std::deque<Thread*>* Scheduler::RunQueue[19];


///
/// \brief Initialize scheduler structures.
///
void Scheduler::Initialize()
{
	for (int i = 0; i < COUNTOF(RunQueue); i++)
    {
		RunQueue[i] = new std::deque<Thread*>();
    }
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
    Lock lock(GlobalLock);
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
            ProcessManager::CurrentThread->m_status = Thread::Status::Ready;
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
        ProcessManager::CurrentThread->m_status = Thread::Status::Running;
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
    EnableInterrupts();
    Lock lock(GlobalLock);

    if (--RemainingQuantum <= 0)
    {
        return ScheduleThread(stack);
    }
    else
    {
        return ProcessManager::CurrentThread->m_kernelStackPointer;
    }
}