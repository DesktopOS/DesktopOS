/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Kernel boot loader
* Desktop Core Component
****************************************/

#include <boot.h>
#include <debug.h>
#include <exception>
#include <io.h>
#include <kernel.h>
#include <kernel_p.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;
using namespace Kernel::Private;

extern unsigned mmPhysicalMemory;
extern Process* psCurrentProcess;
extern InitializationState keInitState;
extern Multiboot* keMultiboot;
int KeInterruptDisableCount;

void KiDetectCPU();

void unexpected_hndl()
{
		try
		{
			throw;
		}
		catch (std::exception& e)
		{
			Kernel::Panic("Unex caught std exception");
		}
		catch (...)
		{
			Kernel::Panic("Unex caught ... exception");
		}
		Kernel::Panic("Unex An unhandled and unexpected exception has occurred.");
		while (true);
}

/**
 * Main startup code for Desktop OS. Initializes the memory manager, object
 * manager, interrupts, and scheduler. In addition, it creates the console and
 * port objects, and sets the timer frequency.
 *
 * Parameters:
 *	info - pointer to the multiboot information structure passed by the
 *		bootloader. Contains important information such as amount of physical
 *		memory present.
 *
 * Technically returns an error code, but this function never returns. It sits
 * in an idle loop until the scheduler switches to the system initialization
 * thread.
 */
extern "C" void startup(Multiboot* info)
{
	keInitState = PHASE_0_PROTECTED;
	keMultiboot = info;
	psCurrentProcess = 0;
	KeInterruptDisableCount = 1;

#ifdef KDEBUG
	kpDebugInit();
#endif

	// Get the amount of physical memory in the system from the bootloader,
	// then set up the list of free physical and virtual pages.
	mmPhysicalMemory = info->mem_upper & 0xFFFFF000;
	mmPhysicalMemory /= 1024;
	mmPhysicalMemory += 4;
	if (mmPhysicalMemory < 12)
		Panic("Desktop requires at least 12 MB of memory");
	MiInitializeFreePages();
	InitializePageTables();
	keInitState = PHASE_1_MEMORY;
	KiDetectCPU();

	// Set up the object manager, and create a few initial directories.
	PrvInitializeObjectManager();
	CreateObject("/System", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Drivers", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Events", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Mappings", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Timers", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Processes", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Devices", DONT_OPEN | DIRECTORY, CREATE_ONLY);
	CreateObject("/System/Devices/Layered", DONT_OPEN | DIRECTORY, CREATE_ONLY);

	keInitState = PHASE_2_OBJECT;

	// Set the timer to fire once every 10 ms. This will be used for timers, as
	// well as for multitasking.
	IoWritePort(0x43, 0x36);
	IoWritePort(0x40, 11931 & 0xFF);
	IoWritePort(0x40, 11931 >> 8);

	// First, some interrupt handlers will be added. Then, we will load the
	// Interrupt Descriptor Table and enable interrupts.
	PrvInitializeInterrupts();
	SetInterruptHandler(0, &isr0, GateType::KernelInterrupt);
	SetInterruptHandler(1, &isr1, GateType::KernelInterrupt);
	SetInterruptHandler(3, &isr3, GateType::KernelTrap);
	SetInterruptHandler(4, &isr4, GateType::KernelTrap);
	SetInterruptHandler(5, &isr5, GateType::KernelInterrupt);
	SetInterruptHandler(6, &isr6, GateType::KernelInterrupt);
	SetInterruptHandler(7, &isr7, GateType::KernelInterrupt);
	SetInterruptHandler(8, &isr8, GateType::KernelInterrupt);
	SetInterruptHandler(9, &isr9, GateType::KernelInterrupt);
	SetInterruptHandler(10, &isr10, GateType::KernelInterrupt);
	SetInterruptHandler(11, &isr11, GateType::KernelInterrupt);
	SetInterruptHandler(12, &isr12, GateType::KernelInterrupt);
	SetInterruptHandler(13, &isr13, GateType::KernelInterrupt);
	SetInterruptHandler(14, &isr14, GateType::KernelTrap);
	SetInterruptHandler(16, &isr16, GateType::KernelInterrupt);

	SetInterruptHandler(32, &irq0, GateType::KernelInterrupt);
	SetInterruptHandler(33, &irq1, GateType::KernelInterrupt);
	SetInterruptHandler(34, &irq2, GateType::KernelInterrupt);
	SetInterruptHandler(35, &irq3, GateType::KernelInterrupt);
	SetInterruptHandler(36, &irq4, GateType::KernelInterrupt);
	SetInterruptHandler(37, &irq5, GateType::KernelInterrupt);
	SetInterruptHandler(38, &irq6, GateType::KernelInterrupt);
	SetInterruptHandler(39, &irq7, GateType::KernelInterrupt);
	SetInterruptHandler(40, &irq8, GateType::KernelInterrupt);
	SetInterruptHandler(41, &irq9, GateType::KernelInterrupt);
	SetInterruptHandler(42, &irq10, GateType::KernelInterrupt);
	SetInterruptHandler(43, &irq11, GateType::KernelInterrupt);
	SetInterruptHandler(44, &irq12, GateType::KernelInterrupt);
	SetInterruptHandler(45, &irq13, GateType::KernelInterrupt);
	SetInterruptHandler(46, &irq14, GateType::KernelInterrupt);
	SetInterruptHandler(47, &irq15, GateType::KernelInterrupt);

	SetInterruptHandler(80, &isr80, GateType::UserTrap);
	SetInterruptHandler(81, &isr81, GateType::KernelTrap);

	std::set_unexpected(&unexpected_hndl);
	std::set_terminate(&abort);
	keInitState = PHASE_3_INTERRUPT;

	// Initialize the scheduler, and add an idle thread. Then, enable the timer
	// interrupt so that task switching can occur.
	InitializeScheduler();
	DbgPrintf("Scheduler initialized");
	Process* system = new Process("");
	DbgPrintf("System process created");
	new Thread(&SystemInit, system, DONT_OPEN);
	DbgPrintf("SystemInit thread created");

	DbgPrintf("IF status=%d", GetInterruptStatus());
	PrvLoadInterruptTable();
	EnableInterrupts();
	DbgPrintf("(2) IF status=%d", GetInterruptStatus());

	// Now that there are kernel threads running, our work here is done. Just
	// loop until the timer interrupt fires for the first time.
	while (true);
}
