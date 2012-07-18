/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2012 Andrew Harper
*
* Kernel panic
* Desktop Core Component
****************************************/

#include <io.h>
#include <kernel.h>
#include <runtime.h>
#include <unwind.h>
using namespace Kernel;

#define MAX_FRAMES  6

unsigned short* keFrameBuffer;
int keX, keY;
extern bool psHasFirstTaskRun;

void Kernel::Breakpoint()
{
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

        if (*framesRemaining == (MAX_FRAMES - 1))
        {
            KiPanicWrite("\n");
	        KiPanicWrite(buf);
        }
    }

    return _URC_NO_REASON; 
}

void Kernel::Panic(const char* message, void* param1, void* param2, void* param3, void* param4)
{
	__asm__ ("cli");
	KiSetupPanic();

	KiPanicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n all programs have been stopped.\n\n   ");
	KiPanicWrite(message);
	char buf[32];

	KiPanicWrite("\n\n Desktop Operating System, Version 1.0 Alpha\n");
	KiPanicWrite(" Copyright (C) 2003-2012 Andrew Harper. All rights reserved.");

	while (true)
	{
		__asm__ __volatile__ ("hlt");
	}
}
