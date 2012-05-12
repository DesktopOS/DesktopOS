/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Register structures
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Kernel::GetRegisters(Registers* reg)
{
	/*__asm__ __volatile__ ("movl %%eax,%0": "=r"(reg->eax));
	__asm__ __volatile__ ("movl %%ebx,%0": "=r"(reg->ebx));
	__asm__ __volatile__ ("movl %%ecx,%0": "=r"(reg->ecx));
	__asm__ __volatile__ ("movl %%edx,%0": "=r"(reg->edx));
	__asm__ __volatile__ ("movl %%esp,%0": "=r"(reg->esp));
	__asm__ __volatile__ ("movl %%ebp,%0": "=r"(reg->ebp));
	__asm__ __volatile__ ("movl %%esi,%0": "=r"(reg->esi));
	__asm__ __volatile__ ("movl %%edi,%0": "=r"(reg->edi));
	__asm__ __volatile__ ("movl %%cr0,%0": "=r"(reg->cr0));
	__asm__ __volatile__ ("movl %%cr2,%0": "=r"(reg->cr2));
	__asm__ __volatile__ ("movl %%cr3,%0": "=r"(reg->cr3));
	__asm__ __volatile__ ("movw %%cs,%0": "=r"(reg->cs));
	__asm__ __volatile__ ("movw %%ds,%0": "=r"(reg->ds));
	__asm__ __volatile__ ("movw %%es,%0": "=r"(reg->es));
	__asm__ __volatile__ ("movw %%fs,%0": "=r"(reg->fs));
	__asm__ __volatile__ ("movw %%gs,%0": "=r"(reg->gs));
	__asm__ __volatile__ ("movw %%ss,%0": "=r"(reg->ss));*/
}
