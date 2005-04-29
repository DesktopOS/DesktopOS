/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel boot loader
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

extern int mmPhysicalMemory;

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
int main(Multiboot* info)
{
	// Get the amount of physical memory in the system from the bootloader,
	// then set up the list of free physical and virtual pages.
	mmPhysicalMemory = info->mem_upper & 0xFFFFF000;
	mmPhysicalMemory /= 1024;
	Memory::InitializeFreePages();
	Memory::InitializePageTables();

	// Set up the object manager, and create a few initial directories. 
	Ob::Initialize();
	new Object("/Timers");
	new Object("/Processes");
	new Object("/Devices");

	// Set the timer to fire once every 10 ms. This will be used for timers, as
	// well as for multitasking.
	Port* p = new Port("/Devices/Port");
	p->Write(0x43, 0x36);
	p->Write(0x40, 11931 & 0xFF);
	p->Write(0x40, 11931 >> 8);
	
	// Setting up initial console
	Console* console = new Console("/Devices/Console");
	console->Write("Desktop Operating System\n");
	console->Write("Copyright (C) 2003-2005 Andrew Harper\n");
	console->Write("Version 1.0 Alpha\n\n");
	console->Write("Loading");

	// First, some interrupt handlers will be added. Then, we will load the
	// Interrupt Descriptor Table and enable interrupts.
	Interrupts intr;
	intr.InitPIC();
	intr.AddInterrupt(0, &isr0, Ring0);
	intr.AddInterrupt(1, &isr1, Ring0);
	intr.AddInterrupt(3, &isr3, Ring0);
	intr.AddInterrupt(4, &isr4, Ring0);
	intr.AddInterrupt(5, &isr5, Ring0);
	intr.AddInterrupt(6, &isr6, Ring0);
	intr.AddInterrupt(7, &isr7, Ring0);
	intr.AddInterrupt(8, &isr8, Ring0);
	intr.AddInterrupt(9, &isr9, Ring0);
	intr.AddInterrupt(10, &isr10, Ring0);
	intr.AddInterrupt(11, &isr11, Ring0);
	intr.AddInterrupt(12, &isr12, Ring0);
	intr.AddInterrupt(13, &isr13, Ring0);
	intr.AddInterrupt(14, &isr14, Ring0);
	intr.AddInterrupt(16, &isr16, Ring0);
	intr.AddInterrupt(33, &irq1, Ring0);
	intr.AddInterrupt(34, &irq2, Ring0);
	intr.AddInterrupt(35, &irq3, Ring0);
	intr.AddInterrupt(36, &irq4, Ring0);
	intr.AddInterrupt(37, &irq5, Ring0);
	intr.AddInterrupt(38, &irq6, Ring0);
	intr.AddInterrupt(39, &irq7, Ring0);
	intr.AddInterrupt(40, &irq8, Ring0);
	intr.AddInterrupt(41, &irq9, Ring0);
	intr.AddInterrupt(42, &irq10, Ring0);
	intr.AddInterrupt(43, &irq11, Ring0);
	intr.AddInterrupt(44, &irq12, Ring0);
	intr.AddInterrupt(45, &irq13, Ring0);
	intr.AddInterrupt(46, &irq14, Ring0);
	intr.AddInterrupt(47, &irq15, Ring0);
	intr.AddInterrupt(80, &isr80, Ring3);
	intr.AddInterrupt(81, &isr81, Ring3);
	intr.LoadInterruptTable();
	IoEnableInterrupts();
	console->Write(".");

	// Initialize the scheduler, and add an idle thread. Then, enable the timer
	// interrupt so that task switching can occur.
	Ps::InitializeScheduler();
	Process* system = new Process("");
	new Thread(&SystemInit, system);
	console->Write(".");
	intr.AddInterrupt(32, &irq0, Ring0);

	// Now that there are kernel threads running, our work here is done. Just
	// loop until the timer interrupt fires for the first time.
	while (true);
}
