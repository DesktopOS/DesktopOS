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

void Kernel::Debug(char* message, unsigned num)
{
	Object* c = Ob::Open("/System/Devices/Console");
	c->Write(message);
	c->Write("  ");
	char buf[32];
	Runtime::ToString(num, buf, 16);
	c->Write(buf);
	c->Write("\n");
}

void Kernel::Panic(char* message, unsigned param)
{
	Io::DisableInterrupts();
	Console* console = (Console*)Ob::Open("/System/Devices/Console");
	console->SetColor(BrightWhite);
	console->SetBackgroundColor(Blue);
	console->ClearScreen();
	
	console->Write("Kernel Panic: ");
	console->Write(message);
	char buf[32];
	if (param)
	{
		Runtime::ToString(param, buf, 16, 8);
		console->Write(" (");
		console->Write(buf);
		console->Write(")");
	}
	console->Write("\n");
	Registers reg;
	GetRegisters(&reg);
	unsigned stack;

	console->Write("\neax: ");
	Runtime::ToString(reg.eax, buf, 16, 8);
	console->Write(buf);
	console->Write("      ebx: ");
	Runtime::ToString(reg.ebx, buf, 16, 8);
	console->Write(buf);
	console->Write("      ecx: ");
	Runtime::ToString(reg.ecx, buf, 16, 8);
	console->Write(buf);
	console->Write("      edx: ");
	Runtime::ToString(reg.edx, buf, 16, 8);
	console->Write(buf);

	console->Write("\nesi: ");
	Runtime::ToString(reg.esi, buf, 16, 8);
	console->Write(buf);
	console->Write("      edi: ");
	Runtime::ToString(reg.edi, buf, 16, 8);
	console->Write(buf);
	console->Write("      esp: ");
	Runtime::ToString(reg.esp, buf, 16, 8);
	console->Write(buf);
	console->Write("      ebp: ");
	Runtime::ToString(reg.ebp, buf, 16, 8);
	console->Write(buf);

	console->Write("\neip: ");
	Runtime::ToString(0, buf, 16, 8);
	console->Write(buf);
	console->Write("      cr0: ");
	Runtime::ToString(reg.cr0, buf, 16, 8);
	console->Write(buf);
	console->Write("      cr2: ");
	Runtime::ToString(reg.cr2, buf, 16, 8);
	console->Write(buf);
	console->Write("      cr3: ");
	Runtime::ToString(reg.cr3, buf, 16, 8);
	console->Write(buf);
	
	console->Write("\n cs: ");
	Runtime::ToString(reg.cs, buf, 16, 4);
	console->Write(buf);
	console->Write("           ds: ");
	Runtime::ToString(reg.ds, buf, 16, 4);
	console->Write(buf);
	console->Write("           es: ");
	Runtime::ToString(reg.es, buf, 16, 4);
	console->Write(buf);
	console->Write("           fs: ");
	Runtime::ToString(reg.fs, buf, 16, 4);
	console->Write(buf);

	console->Write("\n gs: ");
	Runtime::ToString(reg.ss, buf, 16, 4);
	console->Write(buf);
	console->Write("           ss: ");
	Runtime::ToString(reg.ss, buf, 16, 4);
	console->Write(buf);
	
	if (reg.esp < reg.ebp)
	{
		console->Write("\n\nStack backtrace:\n");
		for (int i=0; i<5; i++)
		{
			//if (reg.esp >= reg.ebp)
			//	break;
			__asm__ __volatile__ ("pop %0": "=r"(stack));
			Runtime::ToString(stack, buf, 16, 8);
			console->Write(buf);
			reg.esp += 4;
		}
	}
	
	console->Write("\n\n\nThe operating system has been halted to prevent any damage to your data. Please reboot your computer.\n\n");
	console->Write("\nDesktop Operating System, Version 1.0.0 Alpha\n");
	console->Write("Copyright (C) 2003-2005 Andrew Harper. All rights reserved.");
	while (true)
		__asm__ __volatile__ ("hlt");
}
