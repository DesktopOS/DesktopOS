/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel boot loader
* Desktop Core Component
****************************************/

#include "kernel.h"
using namespace Kernel;
using namespace Kernel::Memory;

int main()
{
	// Setting up initial console
	Console console;
	console.WriteLine("Desktop Operating System is loading...");

	console.WriteLine("\nEnabling paging... ");
	Segments gdt;
	gdt.LoadGlobalDescriptorTable();
	MmInitializeFreePages();
	// Map the first 4 MB of memory
	PageTable pageTable(MmAllocatePage());
	pageTable.MapMemory(0, 4);

	// Add this to the page directory. If we don't have at least one active page
	// table in the page directory, the kernel will panic!
	//KePanic(RtlUnsignedIntegerToString((unsigned long)MmAllocatePage(),16));
	PageDirectory pageDir(MmAllocatePage());
	pageDir.Initialize();
	pageDir.AddPageTable(0, pageTable.GetAddress(), Supervisor, Both, Yes);
	/*PageTable pTable(MmAllocatePage());
	pTable.MapMemory(0x400000, 4);
	pageDir.AddPageTable(1, pTable.GetAddress(), Supervisor, Both, Yes);*/
	StartPaging(pageDir.GetAddress());
	console.WriteLine("DONE");
	
	// First, some interrupt handlers will be added. Then, we will load the
	// Interrupt Descriptor Table and enable interrupts.
	console.Write("\nSetting up interrupts... ");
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
	intr.AddInterrupt(32, &irq0, Ring0);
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
	intr.AddInterrupt(80, &isr80, Ring0);
	intr.LoadInterruptTable();
	IoEnableInterrupts();
    console.WriteLine("DONE");

	RtlUnsignedIntegerToString(16);
	/*unsigned int* p = (unsigned int*)4194300;
	*p = 194;
	Integer x(*p);
	console.WriteLine(x);
	p = (unsigned int*)0x900000;
	*p = 988;
	x.SetNumber(*p);
	console.WriteLine(x);*/

	KeIdleLoop();
}
