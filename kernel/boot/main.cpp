/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Kernel boot loader
* Desktop Core Component
****************************************/

#include <kernel.h>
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
	Ob::Initialize();
	new Object("/System", DONT_OPEN | DIRECTORY);
	new Object("/System/Drivers", DONT_OPEN | DIRECTORY);
	new Object("/System/Events", DONT_OPEN | DIRECTORY);
	new Object("/System/Mappings", DONT_OPEN | DIRECTORY);
	new Object("/System/Timers", DONT_OPEN | DIRECTORY);
	new Object("/System/Processes", DONT_OPEN | DIRECTORY);
	new Object("/System/Devices", DONT_OPEN | DIRECTORY);
	new Object("/System/Devices/Layered", DONT_OPEN | DIRECTORY);

	// Set the timer to fire once every 10 ms. This will be used for timers, as
	// well as for multitasking.
	IoWritePort(0x43, 0x36);
	IoWritePort(0x40, 11931 & 0xFF);
	IoWritePort(0x40, 11931 >> 8);

	// First, some interrupt handlers will be added. Then, we will load the
	// Interrupt Descriptor Table and enable interrupts.
	Io::InitializeInterrupts();
	Io::AddInterrupt(0, &isr0, Ring0);
	Io::AddInterrupt(1, &isr1, Ring0);
	Io::AddInterrupt(3, &isr3, Ring0);
	Io::AddInterrupt(4, &isr4, Ring0);
	Io::AddInterrupt(5, &isr5, Ring0);
	Io::AddInterrupt(6, &isr6, Ring0);
	Io::AddInterrupt(7, &isr7, Ring0);
	Io::AddInterrupt(8, &isr8, Ring0);
	Io::AddInterrupt(9, &isr9, Ring0);
	Io::AddInterrupt(10, &isr10, Ring0);
	Io::AddInterrupt(11, &isr11, Ring0);
	Io::AddInterrupt(12, &isr12, Ring0);
	Io::AddInterrupt(13, &isr13, Ring0);
	Io::AddInterrupt(14, &isr14, Ring0);
	Io::AddInterrupt(16, &isr16, Ring0);

	Io::AddInterrupt(33, &irq1, Ring0);
	Io::AddInterrupt(34, &irq2, Ring0);
	Io::AddInterrupt(35, &irq3, Ring0);
	Io::AddInterrupt(36, &irq4, Ring0);
	Io::AddInterrupt(37, &irq5, Ring0);
	Io::AddInterrupt(38, &irq6, Ring0);
	Io::AddInterrupt(39, &irq7, Ring0);
	Io::AddInterrupt(40, &irq8, Ring0);
	Io::AddInterrupt(41, &irq9, Ring0);
	Io::AddInterrupt(42, &irq10, Ring0);
	Io::AddInterrupt(43, &irq11, Ring0);
	Io::AddInterrupt(44, &irq12, Ring0);
	Io::AddInterrupt(45, &irq13, Ring0);
	Io::AddInterrupt(46, &irq14, Ring0);
	Io::AddInterrupt(47, &irq15, Ring0);

	Io::AddInterrupt(80, &isr80, Ring3);
	Io::AddInterrupt(81, &isr81, Ring0);
	Io::LoadInterruptTable();
	IoSetInterruptStatus(true);

	// Initialize the scheduler, and add an idle thread. Then, enable the timer
	// interrupt so that task switching can occur.
	Ps::InitializeScheduler();
	DbgPrintf("Scheduler initialized");
	Process* system = new Process("");
	DbgPrintf("System process created");
	new Thread(&SystemInit, system, DONT_OPEN);
	DbgPrintf("SystemInit thread created");
	Io::AddInterrupt(32, &irq0, Ring0);

	// Now that there are kernel threads running, our work here is done. Just
	// loop until the timer interrupt fires for the first time.
	while (true);
}
