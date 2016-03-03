/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Thread object
*   Muon Kernel Core Component
**********************************************************/
#include <private/process.h>

namespace Muon::Kernel {

std::deque<Thread *> *RunQueue[MaxPriority];
static Spinlock SchedulerLock;


Thread::Thread(ThreadFunction address, unsigned flags, void *context)
    : Object(CreateObjectFlags::NotPersistent), m_context(context), m_function(address),
    m_kernelStackBase(nullptr), m_kernelStackPointer(nullptr), m_nvContext(new NvContext()),
    m_priority(Priority::Normal), m_process(CurrentPcb()->CurrentProcess), m_queuedPriority(0),
    m_state(State::Creating), m_userStackBase(nullptr), m_userStackPointer(nullptr)
{
    //
    // The thread object is blocked until execution has completed.
    //
    Block();

    //
    // The process reference is released when the thread is destructed.
    //
    m_process->Reference();
    m_id = NextId++;

    m_kernelStackBase =
        reinterpret_cast<uintptr_t *>(ReserveMapping((m_kernelStackPages + 1) * PageSize));

    CommitPages(AddPtr(m_kernelStackBase, PageSize),
                m_kernelStackPages * PageSize,
                MemoryPermissions::ReadWrite);

    m_kernelStackPointer = AddPtr(m_kernelStackBase, (m_kernelStackPages + 1) * PageSize - 8);
    PrepareKernelStack();

    Reference();
    m_queuedPriority = GetAbsolutePriority();
}


Thread::~Thread()
{
    if (m_kernelStackPointer)
    {
        DecommitPages(AddPtr(m_kernelStackBase, PageSize), m_kernelStackPages * PageSize);
    }

    if (m_kernelStackBase)
    {
        FreeReservation(m_kernelStackBase, (m_kernelStackPages + 1) * PageSize);
    }
}


void Thread::AddToRunQueue()
{
    auto priority = GetAbsolutePriority();
    m_state = State::Ready;
    Lock::Region lock(SchedulerLock);
    RunQueue[priority]->push_back(this);

    auto current = CurrentPcb()->CurrentThread;
    if (!current || (current->GetAbsolutePriority() <= priority))
    {
        InvokeScheduler();
    }
}


ThreadRef Thread::Create(ThreadFunction address, unsigned flags, void *context)
{
    if (!address)
    {
        throw InvalidParameterException();
    }

    std::string path("/System/Processes/");
    Process *process = CurrentPcb()->CurrentProcess;
    if (process)
    {
        path.append(std::to_string(process->GetId()));
    }

    path.append("/");
    Thread *newThread = new Thread(address, flags, context);
    path.append(std::to_string(newThread->GetId()));

    bool alreadyExists;
    bool isDirectory;
    Lock::Region lock(NamespaceLock);
    auto container = ValidatePath(path, &alreadyExists, &isDirectory);
    if (alreadyExists || !isDirectory)
    {
        throw OutOfMemoryException();
    }

    AddToNamespace(path, newThread, container);

    newThread->m_state = State::Suspended;
    return newThread->MakeShared();
}


int Thread::EndWait(Object* object)
{
    int priority = -1;
    /*InterruptProtection::Region ipr(Irql::Dispatch);

    m_waitObjects.erase(object);

    // Close object on behalf of m_waits.
    object->Close();

    if (m_waitObjects.empty())
    {
        m_state = State::Ready;

        // Give the thread a temporary priority boost to prevent starvation.
        priority = m_queuedPriority = std::min(GetAbsolutePriority() + Scheduler::EndWaitBoost,
                                               Scheduler::MaxPriority);

        //Scheduler::m_runQueue[m_queuedPriority]->push_front(this);
    }*/

    return priority;
}


int Thread::GetAbsolutePriority()
{
    int priority = static_cast<int>(m_process->GetPriority()) + static_cast<int>(m_priority);
    priority = std::max(priority, 0);
    priority = std::min(priority, 8);
    return priority;
}


handle Thread::GetId()
{
    return m_id;
}


Thread::Priority Thread::GetPriority()
{
    return m_priority;
}


ProcessRef Thread::GetProcess()
{
    return m_process;
}


Thread::State Thread::GetState()
{
    return m_state;
}


ThreadRef Thread::MakeShared()
{
    Reference();
    return std::shared_ptr<Thread>(this, std::mem_fn(&Thread::Close));
}


void Thread::PrepareKernelStack()
{
    //
    // The top of the stack after returning from the trap is 16 bytes from the top of the stack.
    //
    uintptr_t top = reinterpret_cast<uintptr_t>(m_kernelStackPointer - 1);

    //
    // Erase top of stack where execution will begin.
    //
    *m_kernelStackPointer-- = 0;
    *m_kernelStackPointer-- = 0;

    //
    // Align stack pointer down to 16 byte alignment.
    //
    --m_kernelStackPointer;

    //
    // Allocate trap frame on stack.
    //
    TrapFrame *frame;
    m_kernelStackPointer -= sizeof(*frame) / sizeof(uintptr_t);

    //
    // Clear trap frame.
    //
    frame = reinterpret_cast<TrapFrame *>(m_kernelStackPointer);
    memset(frame, 0, sizeof(*frame));

    //
    // Thread execution begins with rsp 16 bytes from the top of the stack.
    //
    frame->Rsp = top;

    //
    // CPUID, IF, and reserved 1 in bit 1.
    //
    frame->Rflags = 0x200202;

    //
    // Kernel code segment.
    //
    frame->Cs = 8;
    frame->Rip = reinterpret_cast<uintptr_t>(KernelThreadStart);
}


void Thread::RemoveFromRunQueue()
{
    /*DisabledInterruptsRegion dir;
    if ((m_state == State::Ready) || (m_state == State::Running))
    {
        auto queue = Scheduler::m_runQueue[m_queuedPriority];
        auto iterator = std::find(queue->begin(), queue->end(), this);
        if (iterator != queue->end())
        {
            queue->erase(iterator);
        }
    }*/
}


void Thread::SelectThread()
{
    Thread *current = CurrentPcb()->CurrentThread;
    Thread *selected = nullptr;

    {
        Lock::Region lock(SchedulerLock);
        for (int i = MaxPriority; i >= 0; --i)
        {
            if (RunQueue[i]->empty())
            {
                continue;
            }

            selected = RunQueue[i]->front();
            RunQueue[i]->pop_front();
            break;
        }
    }

    if (current == selected)
    {
        return;
    }
    else if (selected)
    {
        assert(selected->m_state == State::Ready);
    }
    else
    {
        selected = CurrentPcb()->IdleThread.get();
    }

    selected->m_state = State::Running;
    CurrentPcb()->CurrentThread = selected;
}


void Thread::SetPriority(Priority priority)
{
    /*RemoveFromRunQueue();
    m_priority = priority;

    if ((m_state == State::Ready) || (m_state == State::Running))
    {
        DisabledInterruptsRegion dir;
        m_queuedPriority = GetAbsolutePriority();
        Scheduler::m_runQueue[m_queuedPriority]->push_front(this);
    }*/
}


void Thread::Start()
{
    if (m_state != State::Suspended)
    {
        throw InvalidOperationException();
    }

    AddToRunQueue();
}


void Thread::StartWait(ObjectRef object)
{
    /*{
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

    Scheduler::Yield();*/
}


void Thread::Terminate()
{
    Panic("Terminate");
    /*{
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
    Scheduler::Yield();*/
}
}
