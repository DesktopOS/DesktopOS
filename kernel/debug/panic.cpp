/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel panic
* Desktop Core Component
****************************************/

#include "io.h"
#include "debug.h"
#include <ke.h>
#include <rtl.h>
using namespace Kernel;

void Kernel::Panic(char* message)
{
	IoDisableInterrupts();
	Console* console;
	console = Console::CurrentConsole;
	console->SetDefaultColor(Color::BrightWhite);
	console->SetDefaultBackColor(BackColor::Blue);
	console->ClearScreen(BackColor::Blue);
	
	console->Write("Kernel Panic: ");
	console->WriteLine(message);
	Registers reg;
	GetRegisters(&reg);
	char buf[32];
	unsigned stack;

	console->Write("\neax: ");
	Rtl::ToString(reg.eax, buf, 16, 8);
	console->Write(buf);
	console->Write("      ebx: ");
	Rtl::ToString(reg.ebx, buf, 16, 8);
	console->Write(buf);
	console->Write("      ecx: ");
	Rtl::ToString(reg.ecx, buf, 16, 8);
	console->Write(buf);
	console->Write("      edx: ");
	Rtl::ToString(reg.edx, buf, 16, 8);
	console->WriteLine(buf);

	console->Write("esi: ");
	Rtl::ToString(reg.esi, buf, 16, 8);
	console->Write(buf);
	console->Write("      edi: ");
	Rtl::ToString(reg.edi, buf, 16, 8);
	console->Write(buf);
	console->Write("      esp: ");
	Rtl::ToString(reg.esp, buf, 16, 8);
	console->Write(buf);
	console->Write("      ebp: ");
	Rtl::ToString(reg.ebp, buf, 16, 8);
	console->WriteLine(buf);

	console->Write("eip: ");
	Rtl::ToString(0, buf, 16, 8);
	console->Write(buf);
	console->Write("      cr0: ");
	Rtl::ToString(reg.cr0, buf, 16, 8);
	console->Write(buf);
	console->Write("      cr2: ");
	Rtl::ToString(reg.cr2, buf, 16, 8);
	console->Write(buf);
	console->Write("      cr3: ");
	Rtl::ToString(reg.cr3, buf, 16, 8);
	console->WriteLine(buf);
	
	console->Write(" cs: ");
	Rtl::ToString(reg.cs, buf, 16, 4);
	console->Write(buf);
	console->Write("           ds: ");
	Rtl::ToString(reg.ds, buf, 16, 4);
	console->Write(buf);
	console->Write("           es: ");
	Rtl::ToString(reg.es, buf, 16, 4);
	console->Write(buf);
	console->Write("           fs: ");
	Rtl::ToString(reg.fs, buf, 16, 4);
	console->WriteLine(buf);

	console->Write(" gs: ");
	Rtl::ToString(reg.ss, buf, 16, 4);
	console->Write(buf);
	console->Write("           ss: ");
	Rtl::ToString(reg.ss, buf, 16, 4);
	console->WriteLine(buf);
	
	if (reg.esp < reg.ebp)
	{
		console->WriteLine("\n\nStack backtrace:");
		for (int i=0; i<5; i++)
		{
			if (reg.esp >= reg.ebp)
				break;
			__asm__ __volatile__ ("pop %0": "=r"(stack));
			Rtl::ToString(stack, buf, 16, 8);
			console->WriteLine(buf);
			reg.esp += 4;
		}
	}
	
	console->WriteLine("\n\nThe operating system has been halted to prevent any damage to your data. Please reboot your computer.\n");
	console->WriteLine("\nDesktop Operating System, Version 1.0.0 Alpha");
	console->WriteLine("Copyright (C) 2003-2005 Andrew Harper. All rights reserved.");
	while (true)
		__asm__ __volatile__ ("hlt");
}
