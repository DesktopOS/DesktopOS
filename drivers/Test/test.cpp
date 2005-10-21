/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Keyboard driver
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

extern "C" void AddDevice();
extern "C" void KeyboardInterruptHandler();
extern "C" void WritePort(unsigned adr, unsigned data);
extern "C" int ReadPort();
extern "C" int WritePortAndWait(unsigned val);
extern "C" int ScancodeToChar(unsigned code);
extern "C" void SetLights(bool num, bool caps, bool scrl);

extern "C" void InitializeDriver(Driver* driver)
{
	AddDevice();
}

extern "C" void AddDevice()
{
	//WritePort(0x50, 0xF5);
}

void WritePort(unsigned adr, unsigned data)
{
	unsigned long timeout;
	unsigned stat;

	for (timeout = 500000L; timeout != 0; timeout--)
	{
		stat = IoReadPort(0x64);
		if ((stat & 0x02) == 0)
			break;
	}
	if(timeout == 0)
		return;
	IoWritePort(adr, data);
}

int ReadPort()
{
	unsigned long timeout;
	unsigned stat, data;

	for(timeout = 500000L; timeout != 0; timeout--)
	{
		stat = IoReadPort(0x64);
		if(stat & 0x01)
		{
			data = IoReadPort(0x60);
			if ((stat & 0xC0) == 0)
				return data;
		}
	}
	return -1;
}

int WritePortAndWait(unsigned val)
{
	int got;

	WritePort(0x60, val);
	got = ReadPort();
	if(got != 0xFA)
		return -1;
	return 0;
}
