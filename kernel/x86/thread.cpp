/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Thread architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <exceptions.h>
#include <process.h>
using namespace Kernel;

ArchSpecific::TSS ArchSpecific::m_tss = {};


///
/// \brief Initialize the kernel stack for the current thread.
///
/// Sets up stack structures that will be popped while returning from the timer
/// or yield interrupts and transfers control to the appropriate start
/// function.
///
void Thread::PrepareKernelStack()
{
    void (*start)();
    Process* process = ProcessManager::CurrentProcess;
    if (process && !process->IsSystem())
    {
        start = UserThreadStart;
    }
    else
    {
        start = KernelThreadStart;
    }

    std::atomic_thread_fence(std::memory_order_seq_cst);
    __asm__ __volatile__ ("mov %%esp, %%eax\n"
                          "mov %%ebp, %%ebx\n"
                          "mov %1, %%esp\n"
                          "mov %%esp, %%ebp\n"
                          "push $0x200200\n"    // Flags: ID IF
                          "push $0x8\n"
                          "push %2\n"
                          "pusha\n"
                          "push $0x10\n"
                          "push $0x10\n"
                          "push $0x10\n"
                          "push $0x10\n"
                          "mov %%esp, %0\n"
                          "mov %%eax, %%esp\n"
                          "mov %%ebx, %%ebp": "=r"(m_kernelStackPointer):
                          "r"(m_kernelStackPointer),"r"(start) :"eax","ebx");
}

///
/// \brief Initial function for user-mode threads.
///
/// Sets up stack structures that will place the thread into ring 3 and
/// transfer control to the thread function upon invoking iret.
///
/// \throw NotImplementedException  : Always thrown.
///
void Thread::UserThreadStart()
{
    Thread* thread = ProcessManager::CurrentThread;

    try
    {
        /// \todo Implement.
        throw NotImplementedException();
    }
    catch (OutOfMemoryException& e)
    {
        thread->Terminate();
    }

    thread->m_userStackPointer = thread->m_userStackBase + 8180;
    ThreadFunction* function = reinterpret_cast<ThreadFunction*>(thread->m_userStackPointer - 4);
    *function = thread->m_threadFunction;

    std::atomic_thread_fence(std::memory_order_seq_cst);
    __asm__ __volatile__ ("push $0x23\n"
                          "push %0\n"
                          "pushf\n"
                          "push $0x1B\n"
                          "push %1\n"
                          "mov $0x23, %%eax\n"
                          "mov %%eax, %%ds\n"
                          "mov %%eax, %%es\n"
                          "mov %%eax, %%fs\n"
                          "mov %%eax, %%gs\n"
                          "iret\n"
                          : :"r"(thread->m_userStackPointer - 8),"r"(thread->m_threadFunction));
}