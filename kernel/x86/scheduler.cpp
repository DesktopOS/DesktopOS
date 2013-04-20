/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Scheduler architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <process.h>
using namespace Kernel;


///
/// \brief System idle thread.
///
/// Executes when no other threads are ready. Places the CPU into a low power
/// state until the next interrupt occurs.
///
void Scheduler::IdleThread(void* context)
{
    while (true)
    {
        asm("hlt");
    }
}

///
/// \brief Perform architecture-specific process switching work.
///
/// Switches to the new process's page directory.
///
void Scheduler::SwitchProcess()
{
    std::atomic_thread_fence(std::memory_order_seq_cst);
    __asm__ __volatile__ ("mov %0,%%cr3": :"r"(ProcessManager::CurrentProcess->GetPageDirectory(
        Process::PageDirectoryType::Physical)));
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

///
/// \brief Perform architecture-specific thread switching work.
///
/// Sets esp0 field in TSS to new thread's stack pointer, to be used when
/// switching from ring 3 to ring 0.
///
void Scheduler::SwitchThread()
{
    std::atomic_thread_fence(std::memory_order_seq_cst);
    ArchSpecific::m_tss.esp0 = reinterpret_cast<unsigned>(
                                ProcessManager::CurrentThread->m_kernelStackPointer);
}

///
/// \brief Yield execution to a new thread.
///
void Scheduler::Yield()
{
    if (Interrupts::GetStatus())
    {
        __asm__ __volatile__("int $81");
    }
    else
    {
        throw InvalidOperationException();
    }
}