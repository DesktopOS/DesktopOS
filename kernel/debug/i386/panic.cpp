/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel panic (i386 specific)
* Desktop Core Component
****************************************/

#include "io.h"
#include "debug.h"
using namespace Kernel;

void Kernel::KeDisplayRegisterDump()
{
	Console* console;
	console = Console::CurrentConsole;
	/*unsigned long eax,ebx,ecx,edx,esi,edi,esp,ebp,eip,cs,ds,es,fs,gs,ss;
	__asm__ __volatile__ ("mov eax,%0": "=r"(eax));
	__asm__ __volatile__ ("mov ebx,%0": "=r"(ebx));
	__asm__ __volatile__ ("mov ecx,%0": "=r"(ecx));
	__asm__ __volatile__ ("mov edx,%0": "=r"(edx));
	__asm__ __volatile__ ("mov esi,%0": "=r"(esi));
	__asm__ __volatile__ ("mov edi,%0": "=r"(edi));
	__asm__ __volatile__ ("mov esp,%0": "=r"(esp));
	__asm__ __volatile__ ("mov ebp,%0": "=r"(ebp));
	__asm__ __volatile__ ("mov eip,%0": "=r"(eip));
	__asm__ __volatile__ ("mov cs,%0": "=r"(cs));
	__asm__ __volatile__ ("mov ds,%0": "=r"(ds));
	__asm__ __volatile__ ("mov es,%0": "=r"(es));
	__asm__ __volatile__ ("mov fs,%0": "=r"(fs));
	__asm__ __volatile__ ("mov gs,%0": "=r"(gs));
	__asm__ __volatile__ ("mov ss,%0": "=r"(ss));

	console->Write("eax: ");
	Integer num(eax, 16);
	console->Write(num);
	console->Write("          ebx: ");
	num.SetNumber(ebx);
	console->Write(num);
	console->Write("           fs: ");
	num.SetNumber(fs);
	console->Write(num);
	console->Write("\n gs: ");
	num.SetNumber(gs);
	console->Write(num);
	console->Write("           ss: ");
	num.SetNumber(ss);
	console->Write(num);*/
}

void Kernel::KeDisplayStackTrace()
{
	Console* console;
	console = Console::CurrentConsole;
	Integer num(0, 16);
	/*unsigned long esp,ebp,stack;
	__asm__ __volatile__ ("mov esp,%0": "=r"(esp));
	__asm__ __volatile__ ("mov ebp,%0": "=r"(ebp));

	for (int i=0; i<5; i++)
	{
		if (esp >= ebp)
			break;
		__asm__ __volatile__ ("pop %0": "=r"(stack));
		num.SetNumber(stack);
		console->WriteLine(num);
		esp += 4;
	}*/
}
