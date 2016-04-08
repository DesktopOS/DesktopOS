/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Thread object
*   Muon Kernel Core Component
**********************************************************/
#include <private/process.h>

namespace Muon::Kernel {

constexpr uint_fast64_t MinQuantum = 10000;
constexpr uint_fast64_t MaxQuantum = 50000;
std::deque<Thread *> *RunQueue[MaxPriority + 1];
static Spinlock SchedulerLock;


static void Schedule()
{
    uint_fast8_t lowestPriority = UINT_FAST8_MAX;
    uint_fast64_t highestQuantum = 0;
    int selected;

    //
    // If the current processor does not have a thread, schedule on this processor.
    //
    if (!CurrentPcb()->CurrentThread)
    {
        InvokeScheduler(-1);
        return;
    }

    Lock::Region lock(SchedulerLock);

    for (auto priority = MaxPriority; priority >= 0; --priority)
    {
        if (RunQueue[priority]->empty())
        {
            continue;
        }

        //
        // Find the lowest priority thread currently running on any processor and update all quanta.
        //
        for (auto i = 0; i < ProcessorCount(); ++i)
        {
            lowestPriority = std::min(Pcb(i)->CurrentThread->GetAbsolutePriority(), lowestPriority);
            UpdateQuantum(Pcb(i));
        }

        //
        // If all processors are running higher priority threads, there is nothing left to do.
        //
        if (lowestPriority > priority)
        {
            return;
        }

        //
        // Find the thread with the longest quantum.
        //
        for (auto i = 0; i < ProcessorCount(); ++i)
        {
            if ((Pcb(i)->CurrentThread->GetAbsolutePriority() == lowestPriority) &&
                (Pcb(i)->Quantum >= highestQuantum))
            {
                highestQuantum = Pcb(i)->Quantum;
                selected = i;
            }
        }
    }

    lock.Release();

    //
    // No thread has run long enough to be preempted.
    //
    if (highestQuantum < MinQuantum)
    {
        return;
    }

    InvokeScheduler(selected);
}


Thread::Thread(unsigned id, ThreadFunction address, void *context)
    : Object("/System/Processes/" + std::to_string(CurrentPcb()->CurrentProcess->GetId()) + "/" + std::to_string(id)),
    m_context(context), m_function(address), m_id(id), m_kernelStackBase(nullptr),
    m_kernelStackPointer(nullptr), m_nvContext(new NvContext()), m_priority(Priority::Normal),
    m_process(CurrentPcb()->CurrentProcess), m_queuedPriority(0), m_state(State::Creating),
    m_userStackBase(nullptr), m_userStackPointer(nullptr)
{
    Unsignal();

    //
    // The process reference is released when the thread is destructed.
    //
    m_process->Reference();

    m_kernelStackBase =
        reinterpret_cast<uintptr_t *>(ReserveMapping((m_kernelStackPages + 1) * PageSize));

    CommitPages(AddPtr(m_kernelStackBase, PageSize),
                m_kernelStackPages * PageSize,
                MemoryPermissions::ReadWrite);

    m_kernelStackPointer = AddPtr(m_kernelStackBase, (m_kernelStackPages + 1) * PageSize - 8);
    PrepareKernelStack();

    m_queuedPriority = GetAbsolutePriority();
    m_state = State::Suspended;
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

    {
        Lock::Region lock(SchedulerLock);
        RunQueue[priority]->push_back(this);
    }

    Schedule();
}


ThreadRef Thread::Create(ThreadFunction address, void *context)
{
    if (!address)
    {
        throw InvalidParameterException();
    }

    return (new Thread(NextId++, address, context))->MakeShared<Thread>();
}


ThreadRef Thread::Current()
{
    return CurrentPcb()->CurrentThread->MakeShared<Thread>();
}


void Thread::EndWait(Object *object)
{
    assert(m_state == State::Waiting);

    {
        Lock::Region lock(m_threadLock);
        m_awaiting.erase(object);
    }

    AddToRunQueue();
}


uint_fast8_t Thread::GetAbsolutePriority()
{
    auto priority = static_cast<int_fast8_t>(m_process->GetPriority()) +
                    static_cast<int_fast8_t>(m_priority);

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
    bool timerNeeded = false;

    Lock::Region lock(SchedulerLock);
    for (int i = MaxPriority; i >= 0; --i)
    {
        if (RunQueue[i]->empty())
        {
            continue;
        }

        selected = RunQueue[i]->front();
        RunQueue[i]->pop_front();

        //
        // If there are other threads at the current priority waiting to run, set a timer to
        // ensure that the thread is preempted.
        //
        if (RunQueue[i]->size())
        {
            timerNeeded = true;
        }

        break;
    }

    if (current && (current == selected))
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

    //
    // Reset quantum information since a new thread has been selected. The order is very important
    // since this information can be updated externally (e.g. by the timer handler).
    //
    auto now = GetMonotonicTicks();
    CurrentPcb()->LastQuantumTick = now;
    CurrentPcb()->Quantum = 0;

    selected->m_state = State::Running;
    CurrentPcb()->CurrentThread = selected;

    if (timerNeeded)
    {
        lock.Release();
        DbgPrintf("Requesting thread quantum timer %lu", now + MaxQuantum);
        RequestTimer(now + MaxQuantum);
    }
}


void Thread::SetPriority(Priority priority)
{
    m_priority = priority;

    //
    // TODO: Deal with rescheduling.
    //
}


void Thread::Start()
{
    if (m_state != State::Suspended)
    {
        throw InvalidOperationException();
    }

    Reference();
    AddToRunQueue();
}


void Thread::StartWait(Object *object)
{
    assert(m_state == State::Running);

    {
        Lock::Region lock(m_threadLock);
        m_awaiting.insert(object);
    }

    m_state = State::Waiting;
    InvokeScheduler(-1);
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
