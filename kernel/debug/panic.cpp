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
using namespace Kernel;

void Kernel::KePanic(char* message)
{
	IoDisableInterrupts();
	Console* console;
	console = Console::CurrentConsole;
	console->SetDefaultColor(Color::BrightWhite);
	console->SetDefaultBackColor(BackColor::Blue);
	console->ClearScreen(BackColor::Blue);
	
	console->Write("Kernel Panic: ");
	console->WriteLine(message);
	//KeDisplayRegisterDump();	
	console->WriteLine("\n\nStack backtrace:");
	//KeDisplayStackTrace();
	
	console->WriteLine("\n\nThe operating system has been halted to prevent any damage to your data. Please reboot your computer.\n");
	console->WriteLine("\nDesktop Operating System, Version 1.0.0 Alpha");
	console->WriteLine("Copyright (C) 2003-2005 Andrew Harper. All rights reserved.");
	asm("hlt");
}

void Kernel::KeDisplayRegisterDump()
{
	Console* console;
	console = Console::CurrentConsole;
	/*unsigned long eax,ebx,ecx,edx,esi,edi,esp,ebp,eip,cs,ds,es,fs,gs,ss;
	asm ("movl %%eax,%0": "=m"(eax));
	asm ("mov %%ebx,%%eax": "=a"(ebx));
	asm ("mov %%ecx,%%eax": "=a"(ecx));
	asm ("movl %%edx,%0": "=m"(edx));
	asm ("movl %%esi,%0": "=m"(esi));
	asm ("movl %%edi,%0": "=m"(edi));
	asm ("movl %%esp,%0": "=m"(esp));
	asm ("movl %%ebp,%0": "=m"(ebp));
	asm ("movl %%eip,%0": "=m"(eip));
	asm ("movw %%cs,%0": "=r"(cs));
	asm ("movw %%ds,%0": "=r"(ds));
	asm ("movw %%es,%0": "=r"(es));
	asm ("movw %fs,%0": "=r"(fs));
	asm ("movw %gs,%0": "=r"(gs));
	asm ("movw %ss,%0": "=r"(ss));

	Registers reg;
	get_registers(reg);

	console->Write("eax: ");
	Integer num(reg.eax, 16);
	console->Write(num);
	console->Write("          ebx: ");
	num.SetNumber(reg.ebx);
	console->Write(num);
	console->Write("          ecx: ");
	num.SetNumber(reg.ecx);
	console->Write(num);
	console->Write("          edx: ");
	num.SetNumber(reg.edx);
	console->WriteLine(num);
	console->Write("esi: ");
	num.SetNumber(reg.esi);
	console->Write(num);
	console->Write("          edi: ");
	num.SetNumber(reg.edi);
	console->Write(num);
	console->Write("          esp: ");
	num.SetNumber(reg.esp);
	console->Write(num);
	console->Write("          ebp: ");
	num.SetNumber(reg.ebp);
	console->WriteLine(num);
	console->Write("eip: ");
	num.SetNumber(reg.eip);
	console->Write(num);
	console->Write("           cs: ");
	num.SetNumber(reg.cs);
	console->Write(num);
	console->Write("           ds: ");
	num.SetNumber(reg.ds);
	console->Write(num);
	console->Write("           fs: ");
	num.SetNumber(reg.fs);
	console->WriteLine(num);
	console->Write(" gs: ");
	num.SetNumber(reg.gs);
	console->Write(num);
	console->Write("           ss: ");
	num.SetNumber(reg.ss);
	console->WriteLine(num);*/
}

void Kernel::KeDisplayStackTrace()
{
	/*Console* console;
	console = Console::CurrentConsole;
	Integer num(0, 16);
	unsigned long stack;
	
	Registers reg;
	//get_registers(reg);

	for (int i=0; i<5; i++)
	{
		if (reg.esp >= reg.ebp)
			break;
		__asm__ __volatile__ ("pop %0": "=r"(stack));
		num.SetNumber(stack);
		console->WriteLine(num);
		reg.esp += 4;
	}*/
}
