/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Kernel panic
* Desktop Core Component
****************************************/

#include <io.h>
#include <ke.h>
#include <rtl.h>
using namespace Kernel;

unsigned short* keFrameBuffer;
int keX, keY;
extern bool psHasFirstTaskRun;

void Kernel::Debug(const char* message, unsigned num1, unsigned num2, unsigned num3, unsigned num4)
{
	if (!psHasFirstTaskRun)
		return;
	File* c = Open("/System/Devices/Console", FILE_WRITE);
	if (FAILURE(c))
		return;
	c->Write(message);
	c->Write("  ");
	char buf[32];
	Runtime::ToString(num1, buf, 16);
	c->Write(buf);
	c->Write(", ");
	Runtime::ToString(num2, buf, 16);
	c->Write(buf);
	c->Write(", ");
	Runtime::ToString(num3, buf, 16);
	c->Write(buf);
	c->Write(", ");
	Runtime::ToString(num4, buf, 16);
	c->Write(buf);
	c->Write("\n");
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

void KiSetupPanic()
{
	IoSetInterruptStatus(false);
	keFrameBuffer = (unsigned short*)0xc00b8000;
	keX = 0;
	keY = 0;
	for (int i=0; i<2000; i++)
		keFrameBuffer[i] = ' ' | 0x4000;
}

void Kernel::Panic(const char* message, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	unsigned* esp;
		__asm__ __volatile__ ("mov %%esp, %0": "=r"(esp));
	KiSetupPanic();
	
	KiPanicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n all programs have been stopped.\n\n   ");
	KiPanicWrite(message);
	char buf[32];
	Runtime::ToString(param1, buf, 16, 8);
	KiPanicWrite("\n   Error code: ");
	KiPanicWrite(buf);
	Runtime::ToString(param2, buf, 16, 8);
	KiPanicWrite(", ");
	KiPanicWrite(buf);
	Runtime::ToString(param3, buf, 16, 8);
	KiPanicWrite(", ");
	KiPanicWrite(buf);
	Runtime::ToString(param4, buf, 16, 8);
	KiPanicWrite(", ");
	KiPanicWrite(buf);
	
	Registers reg;
	GetRegisters(&reg);

	KiPanicWrite("\n\n\nRegisters:\n eax: ");
	Runtime::ToString(reg.eax, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      ebx: ");
	Runtime::ToString(reg.ebx, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      ecx: ");
	Runtime::ToString(reg.ecx, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      edx: ");
	Runtime::ToString(reg.edx, buf, 16, 8);
	KiPanicWrite(buf);

	KiPanicWrite("\n esi: ");
	Runtime::ToString(reg.esi, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      edi: ");
	Runtime::ToString(reg.edi, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      esp: ");
	Runtime::ToString(reg.esp, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      ebp: ");
	Runtime::ToString(reg.ebp, buf, 16, 8);
	KiPanicWrite(buf);

	KiPanicWrite("\n eip: ");
	Runtime::ToString(0, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      cr0: ");
	Runtime::ToString(reg.cr0, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      cr2: ");
	Runtime::ToString(reg.cr2, buf, 16, 8);
	KiPanicWrite(buf);
	KiPanicWrite("      cr3: ");
	Runtime::ToString(reg.cr3, buf, 16, 8);
	KiPanicWrite(buf);
	
	KiPanicWrite("\n  cs: ");
	Runtime::ToString(reg.cs, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           ds: ");
	Runtime::ToString(reg.ds, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           es: ");
	Runtime::ToString(reg.es, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           fs: ");
	Runtime::ToString(reg.fs, buf, 16, 4);
	KiPanicWrite(buf);

	KiPanicWrite("\n  gs: ");
	Runtime::ToString(reg.ss, buf, 16, 4);
	KiPanicWrite(buf);
	KiPanicWrite("           ss: ");
	Runtime::ToString(reg.ss, buf, 16, 4);
	KiPanicWrite(buf);
	
	KiPanicWrite("\n\nStack backtrace:");
	for (int i=0; i<6; i++)
	{
		Runtime::ToString(esp[i], buf, 16, 8);
		KiPanicWrite("\n ");
		KiPanicWrite(buf);
	}
	
	KiPanicWrite("\n\n Desktop Operating System, Version 1.0.0 Alpha\n");
	KiPanicWrite(" Copyright (C) 2003-2008 Andrew Harper. All rights reserved.");
	while (true)
		__asm__ __volatile__ ("hlt");
}
