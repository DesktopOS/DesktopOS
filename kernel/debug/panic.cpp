/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2012 Andrew Harper
*
* Kernel panic
* Desktop Core Component
****************************************/

#include <debug.h>
#include <io.h>
#include <kernel.h>
#include <runtime.h>
#include <unwind.h>
using namespace Kernel;

unsigned short* keFrameBuffer;
int keX, keY;
extern bool psHasFirstTaskRun;

LoadedDriver ioLoadedDrivers[10];

void KiPanicWriteCharacter(char chr)
{
	unsigned short* pChar;

	pChar = keFrameBuffer + (keY * 80 + keX);
	switch (chr)
	{
		case '\n':
			keX = 0;
			keY++;
			break;
		case 8:
			if (keX == 0)
			{
				if (keY > 0)
				{
					keY--;
					keX = 79;
					*(pChar-1) = ((unsigned char)' ' | 0x4f00);
				}
			}
			else
			{
				keX--;
				*(pChar-1) = ((unsigned char)' ' | 0x4f00);
			}
			break;
		default:
			keX++;
			*pChar = ((unsigned char)chr | 0x4f00);
	}
	if (keX > 79)
	{
		keX = 0;
		keY++;
	}
}

void KiPanicWrite(const char* message)
{
	for (unsigned i = 0; ; i++)
	{
		if (message[i])
			KiPanicWriteCharacter(message[i]);
		else
			return;
	}
}

void KiSetupPanic()
{
	keFrameBuffer = (unsigned short*)0xc00b8000;
	keX = 0;
	keY = 0;
	for (int i=0; i<2000; i++)
		keFrameBuffer[i] = ' ' | 0x4000;
}

_Unwind_Reason_Code PanicBacktraceCallback(_Unwind_Context* context, void* arg)
{
    int* framesRemaining = reinterpret_cast<int*>(arg);

    if (--*framesRemaining >= 0)
    { 
        char buf[32];
        ToString((unsigned)_Unwind_GetIP(context), buf, 16, 8);
        KiPanicWrite("\n");
	    KiPanicWrite(buf);
    }

    return _URC_NO_REASON; 
}

void Kernel::Panic(const char* message, void* param1, void* param2, void* param3, void* param4)
{
	__asm__ ("cli");
	DisableInterrupts();

	DbgPrintf("%s (%u, %u, %u, %u)", message, param1, param2, param3, param4);
	unsigned* esp;
	__asm__ __volatile__ ("mov %%esp, %0": "=r"(esp));
	KiSetupPanic();

	KiPanicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n all programs have been stopped.\n\n   ");
	KiPanicWrite(message);
	char buf[32];
	/*ToString(param1, buf, 16, 8);
	KiPanicWrite("\n   Error code: ");
	KiPanicWrite(buf);
	ToString(param2, buf, 16, 8);
	KiPanicWrite(", ");
	KiPanicWrite(buf);
	ToString(param3, buf, 16, 8);
	KiPanicWrite(", ");
	KiPanicWrite(buf);
	ToString(param4, buf, 16, 8);
	KiPanicWrite(", ");
	KiPanicWrite(buf);*/

	/*Registers reg;
	GetRegisters(&reg);

	KiPanicWrite("\n\nRegisters:\n eax: ");
	ToString(reg.eax, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      ebx: ");
	ToString(reg.ebx, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      ecx: ");
	ToString(reg.ecx, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      edx: ");
	ToString(reg.edx, buf, 16, 8);
	KiPanicWrite(buf);

	KiPanicWrite("\n esi: ");
	ToString(reg.esi, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      edi: ");
	ToString(reg.edi, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      esp: ");
	ToString(reg.esp, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      ebp: ");
	ToString(reg.ebp, buf, 16, 8);
	KiPanicWrite(buf);*/

    KiPanicWrite("\n\nBacktrace:");
    int maxFrames = 4;
    _Unwind_Backtrace(PanicBacktraceCallback, &maxFrames); 

	/*KiPanicWrite("\n eip: ");
	ToString(0, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      cr0: ");
	ToString(reg.cr0, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      cr2: ");
	ToString(reg.cr2, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      cr3: ");
	ToString(reg.cr3, buf, 16, 8);
	KiPanicWrite(buf);

	KiPanicWrite("\n  cs: ");
	ToString(reg.cs, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           ds: ");
	ToString(reg.ds, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           es: ");
	ToString(reg.es, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           fs: ");
	ToString(reg.fs, buf, 16, 4);
	KiPanicWrite(buf);

	KiPanicWrite("\n  gs: ");
	ToString(reg.ss, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           ss: ");
	ToString(reg.ss, buf, 16, 4);
	KiPanicWrite(buf);

	KiPanicWrite("\n\nStack backtrace:");
	for (int i=0; i<6; i++)
	{
		ToString(esp[i], buf, 16, 8);
		KiPanicWrite("\n ");
		KiPanicWrite(buf);
	}*/

	KiPanicWrite("\n\nLoaded drivers:");
	for (int i = 0; i < 10; i++)
	{
		if (ioLoadedDrivers[i].address)
		{
			KiPanicWrite("\n");
			KiPanicWrite(ioLoadedDrivers[i].name);
			KiPanicWrite("   .text = ");
			ToString(reinterpret_cast<unsigned>(ioLoadedDrivers[i].address), buf, 16);
			KiPanicWrite(buf);
		}
	}

	KiPanicWrite("\n\n Desktop Operating System, Version 1.0 Alpha\n");
	KiPanicWrite(" Copyright (C) 2003-2012 Andrew Harper. All rights reserved.");

	while (true)
	{
#ifndef KDEBUG
		__asm__ __volatile__ ("hlt");
#endif
	}
}
