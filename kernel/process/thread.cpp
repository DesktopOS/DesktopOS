/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Thread object
*   Desktop Kernel Core Component
**********************************************************/
#include <malloc.h>
#include <process.h>
using namespace Kernel;

Thread* ProcessManager::CurrentThread = nullptr;


///
/// \brief Initialize the thread.
///
/// Initializes the thread.
///
/// \param address  : Start address of the thread.
/// \param flags    : Thread creation flags.
///
Thread::Thread(ThreadFunction address, int flags)
    : Object(CreateFlags::NotPersistent), m_priority(Priority::Normal),
    m_process(ProcessManager::CurrentProcess), m_status(Status::Ready), m_threadFunction(address),
    m_userStackBase(nullptr), m_userStackPointer(nullptr)
{
    // The process reference is released when the thread is destructed.
    m_process->Reference();

    {
        Lock lock(ProcessManager::GlobalLock);
        m_id = ProcessManager::NextThreadId++;
    }

    m_kernelStackBase = reinterpret_cast<char*>(memalign(0x1000, 0x2000));
    m_kernelStackPointer = m_kernelStackBase + 0x2000;
    PrepareKernelStack();

    {
        Lock lock(Scheduler::GlobalLock);

        //
        // A reference to the thread must be retained until termination, at
        // which time it will be released.
        //
        Reference();
        Scheduler::RunQueue[GetAbsolutePriority()]->push_front(this);
    }
}

///
/// \brief Thread destructor.
///
Thread::~Thread()
{
    free(m_kernelStackBase);
    free(m_userStackBase);
}

///
/// \brief Get the combined process and thread priority.
///
/// \return Priority, where 0 is the lowest and 18 is the highest.
///
int Thread::GetAbsolutePriority()
{
    int priority = static_cast<int>(m_process->GetPriority()) + static_cast<int>(m_priority);
    priority = std::max(priority, 0);
    priority = std::min(priority, 18);
    return priority;
}

///
/// \brief Get the ID of the thread.
///
/// \return Thread ID.
///
handle Thread::GetId()
{
    return m_id;
}

///
/// \brief Get the priority of the thread.
///
/// \return Thread priority, not combined with process priority.
///
Thread::Priority Thread::GetPriority()
{
    return m_priority;
}

///
/// \brief Get the thread's process.
///
/// \return RAII wrapper around the process.
///
ProcessRAII Thread::GetProcess()
{
    return m_process;
}

///
/// \brief Get the thread's execution status.
///
/// \return Thread execution status.
///
Thread::Status Thread::GetStatus()
{
    return m_status;
}

///
/// \brief Initial function for kernel threads.
///
/// Calls the thread function and terminates the thread upon the thread
/// function's return.
///
void Thread::KernelThreadStart()
{
    ProcessManager::CurrentThread->m_threadFunction();
    ProcessManager::CurrentThread->Terminate();
}

///
/// \brief Remove thread from the run queues.
///
void Thread::RemoveFromRunQueue()
{
    Lock lock(Scheduler::GlobalLock);
    if ((m_status == Status::Ready) || (m_status == Status::Running))
    {
        auto queue = Scheduler::RunQueue[GetAbsolutePriority()];
        auto iterator = std::find(queue->begin(), queue->end(), this);
        if (iterator != queue->end())
        {
            queue->erase(iterator);
        }
    }
}

///
/// \brief Set thread priority.
///
/// Sets the thread priority and moves the thread to a new run queue if needed.
///
/// \param priority : New thread priority.
///
void Thread::SetPriority(Priority priority)
{
    RemoveFromRunQueue();
    m_priority = priority;

    if ((m_status == Status::Ready) || (m_status == Status::Running))
    {
        Scheduler::RunQueue[GetAbsolutePriority()]->push_front(this);
    }
}

///
/// \brief Terminate the thread.
///
void Thread::Terminate()
{
    RemoveFromRunQueue();
    m_status = Status::Terminated;
    Close();
    Scheduler::Yield();
}