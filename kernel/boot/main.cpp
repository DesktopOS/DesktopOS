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
#include <memory.h>
#include <process.h>
using namespace Kernel;

extern unsigned mmPhysicalMemory;
extern Process* psCurrentProcess;
extern Multiboot* keMultiboot;

void KiDetectCPU();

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
	keMultiboot = info;
	psCurrentProcess = 0;

#ifdef KDEBUG
	kpDebugInit();
#endif

	// Get the amount of physical memory in the system from the bootloader,
	// then set up the list of free physical and virtual pages.
	mmPhysicalMemory = info->mem_upper & 0xFFFFF000;
	mmPhysicalMemory /= 1024;
	mmPhysicalMemory += 4;
	if (mmPhysicalMemory < 12)
		Panic("Desktop requires at least 12MB of memory.");
	MiInitializeFreePages();
	InitializePageTables();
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

	// Set the timer to fire once every 10 ms. This will be used for timers, as
	// well as for multitasking.
	IoWritePort(0x43, 0x36);
	IoWritePort(0x40, 11931 & 0xFF);
	IoWritePort(0x40, 11931 >> 8);

	// First, some interrupt handlers will be added. Then, we will load the
	// Interrupt Descriptor Table and enable interrupts.
	PrvInitializeInterrupts();
	IoAddInterrupt(0, &isr0, Ring0);
	IoAddInterrupt(1, &isr1, Ring0);
	IoAddInterrupt(3, &isr3, Ring0);
	IoAddInterrupt(4, &isr4, Ring0);
	IoAddInterrupt(5, &isr5, Ring0);
	IoAddInterrupt(6, &isr6, Ring0);
	IoAddInterrupt(7, &isr7, Ring0);
	IoAddInterrupt(8, &isr8, Ring0);
	IoAddInterrupt(9, &isr9, Ring0);
	IoAddInterrupt(10, &isr10, Ring0);
	IoAddInterrupt(11, &isr11, Ring0);
	IoAddInterrupt(12, &isr12, Ring0);
	IoAddInterrupt(13, &isr13, Ring0);
	IoAddInterrupt(14, &isr14, Ring0);
	IoAddInterrupt(16, &isr16, Ring0);

	IoAddInterrupt(33, &irq1, Ring0);
	IoAddInterrupt(34, &irq2, Ring0);
	IoAddInterrupt(35, &irq3, Ring0);
	IoAddInterrupt(36, &irq4, Ring0);
	IoAddInterrupt(37, &irq5, Ring0);
	IoAddInterrupt(38, &irq6, Ring0);
	IoAddInterrupt(39, &irq7, Ring0);
	IoAddInterrupt(40, &irq8, Ring0);
	IoAddInterrupt(41, &irq9, Ring0);
	IoAddInterrupt(42, &irq10, Ring0);
	IoAddInterrupt(43, &irq11, Ring0);
	IoAddInterrupt(44, &irq12, Ring0);
	IoAddInterrupt(45, &irq13, Ring0);
	IoAddInterrupt(46, &irq14, Ring0);
	IoAddInterrupt(47, &irq15, Ring0);

	IoAddInterrupt(80, &isr80, Ring3);
	IoAddInterrupt(81, &isr81, Ring0);
	PrvLoadInterruptTable();
	SetInterruptStatus(true);

	std::set_terminate(&abort);

	// Initialize the scheduler, and add an idle thread. Then, enable the timer
	// interrupt so that task switching can occur.
	InitializeScheduler();
	DbgPrintf("Scheduler initialized");
	Process* system = new Process("");
	DbgPrintf("System process created");
	new Thread(&SystemInit, system, DONT_OPEN);
	DbgPrintf("SystemInit thread created");
	IoAddInterrupt(32, &irq0, Ring0);

	// Now that there are kernel threads running, our work here is done. Just
	// loop until the timer interrupt fires for the first time.
	while (true);
}
