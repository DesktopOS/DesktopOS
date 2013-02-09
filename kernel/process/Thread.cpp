/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Thread object
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <malloc.h>
#include <process.h>
using namespace Kernel;

Thread* ProcessManager::CurrentThread = nullptr;


///
/// \brief Initialize the thread.
///
/// \param address  : Start address of the thread.
/// \param flags    : Thread creation flags.
///
Thread::Thread(ThreadFunction address, int flags, void* context)
    : Object(CreateObjectFlags::NotPersistent), m_context(context), m_priority(Priority::Normal),
    m_process(ProcessManager::CurrentProcess), m_queuedPriority(0), m_state(State::Ready),
    m_threadFunction(address), m_userStackBase(nullptr), m_userStackPointer(nullptr)
{
    // The thread object is blocked until execution has completed.
    Block();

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
        DisabledInterruptsRegion dir;

        //
        // A reference to the thread must be retained until termination, at
        // which time it will be released.
        //
        Reference();
        m_queuedPriority = GetAbsolutePriority();
        Scheduler::m_runQueue[m_queuedPriority]->push_front(this);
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
/// \brief Create a thread.
///
/// Responsible for instantiating the thread object and placing it into the
/// object namespace.
///
/// \param address      : Address of starting function.
/// \param flags        : Flags to use during thread creation.
///
/// \throw InvalidParameterException    : A null address was specified.
/// \throw OutOfMemoryException         : The thread object could not be placed
///                                       into the object namespace.
///
/// \return RAII wrapper around the thread.
///
ThreadRAII Thread::Create(ThreadFunction address, int flags, void* context)
{
    if (!address)
    {
        throw InvalidParameterException();
    }

    std::string path("/System/Processes/");
    Process* process = ProcessManager::CurrentProcess;
    if (process)
    {
        path.append(std::to_string(process->GetId()));
    }
    else
    {
        path.append("0");
    }

    path.append("/");
    Thread* newThread = new Thread(address, flags, context);
    path.append(std::to_string(newThread->GetId()));

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);
        if (alreadyExists || !isDirectory)
        {
            throw OutOfMemoryException();
        }

        ObjectManager::Add(path, newThread, token);
        return newThread->MakeShared();
    }
}

///
/// \brief Cease waiting for the specified object.
///
/// Places the thread back into the run queue if there are no other objects
/// being waited upon.
///
/// \param object   : Object for which the wait should be stopped.
///
/// \return Temporary priority level, or -1 if the thread was not awakened.
///
int Thread::EndWait(Object* object)
{
    int priority = -1;
    DisabledInterruptsRegion dir;

    m_waitObjects.erase(object);

    // Close object on behalf of m_waits.
    object->Close();

    if (m_waitObjects.empty())
    {
        m_state = State::Ready;

        // Give the thread a temporary priority boost to prevent starvation.
        priority = m_queuedPriority = std::min(GetAbsolutePriority() + Scheduler::EndWaitBoost,
                                               Scheduler::MaxPriority);

        Scheduler::m_runQueue[m_queuedPriority]->push_front(this);
    }

    return priority;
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
Thread::State Thread::GetState()
{
    return m_state;
}

///
/// \brief Initial function for kernel threads.
///
/// Calls the thread function and terminates the thread upon the thread
/// function's return.
///
void Thread::KernelThreadStart()
{
    auto thread = ProcessManager::CurrentThread;
    thread->m_threadFunction(thread->m_context);
    thread->Terminate();
}

ThreadRAII Thread::MakeShared()
{
    Reference();
    return std::shared_ptr<Thread>(this, std::mem_fn(&Thread::Close));
}

///
/// \brief Remove thread from the run queues.
///
void Thread::RemoveFromRunQueue()
{
    DisabledInterruptsRegion dir;
    if ((m_state == State::Ready) || (m_state == State::Running))
    {
        auto queue = Scheduler::m_runQueue[m_queuedPriority];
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

    if ((m_state == State::Ready) || (m_state == State::Running))
    {
        DisabledInterruptsRegion dir;
        m_queuedPriority = GetAbsolutePriority();
        Scheduler::m_runQueue[m_queuedPriority]->push_front(this);
    }
}

///
/// \brief Put thread into wait state.
///
/// \param object   : Object on which to wait.
///
void Thread::StartWait(ObjectRAII object)
{
    {
        DisabledInterruptsRegion dir;

        object->Reference();
        Scheduler::m_waits->insert(std::make_pair(object.get(), this));

        //
        // Intentionally skip referencing object for the m_waitObjects list. We
        // will rely on the reference from m_waits.
        //
        m_waitObjects.insert(object.get());

        RemoveFromRunQueue();
        m_state = State::Waiting;
    }

    Scheduler::Yield();
}

///
/// \brief Terminate the thread.
///
void Thread::Terminate()
{
    {
        DisabledInterruptsRegion dir;

        RemoveFromRunQueue();
        m_state = State::Terminated;

        // Remove this thread from the global wait multimap.
        if (m_waitObjects.size())
        {
            for (auto it = Scheduler::m_waits->begin(); it != Scheduler::m_waits->end(); ++it)
            {
                if ((*it).second == this)
                {
                    ((*it).first)->Close();
                    auto oldIt = it;
                    Scheduler::m_waits->erase(oldIt);
                }
            }
        }
    }

    Signal();
    Close();
    
    // Schedule a new thread.
    Scheduler::Yield();
}