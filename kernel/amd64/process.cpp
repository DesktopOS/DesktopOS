/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Process architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <elf.h>
#include <malloc.h>
#include <process.h>
using namespace Kernel;

unsigned char ElfHeader::NativeClass()
{
    return ELFCLASS64;
}

unsigned short ElfHeader::NativeMachine()
{
    return EM_X86_64;
}

///
/// \brief Initialize system page directory.
///
void Process::InitializePageDirectory()
{

}

///
/// \brief Perform architecture-specific process switching work.
///
/// Switches to the new process's page directory.
///
void Scheduler::SwitchProcess()
{
}

///
/// \brief Perform architecture-specific thread switching work.
///
/// Sets esp0 field in TSS to new thread's stack pointer, to be used when
/// switching from ring 3 to ring 0.
///
void Scheduler::SwitchThread()
{
}

void Thread::PrepareKernelStack()
{

}
