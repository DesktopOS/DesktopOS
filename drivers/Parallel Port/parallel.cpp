/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Console driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
using namespace Kernel;

extern "C" void AddDevice();
extern "C" Status ReadBits();
extern "C" Status WriteBits(unsigned bits);
extern "C" Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4);

Driver* driver;


extern "C" void InitializeDriver(Driver* drv)
{
	driver = drv;
	AddDevice();
}

void AddDevice()
{
	new Device("/System/Devices/Parallel Port", driver);
	IoReadPort(0x379);
	IoWritePort(0x37a, 0);
	IoReadPort(0x379);
}

Status ReadBits()
{
	return (Status)IoReadPort(0x378);
}

Status WriteBits(unsigned bits)
{
	IoWritePort(0x378, bits);
	return OK;
}

Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	IoControlNextDevice(ioreq, code, param1, param2, param3, param4);
	switch (code)
	{
	case PARALLEL_READ_BITS:
		return ReadBits();
	case PARALLEL_WRITE_BITS:
		return WriteBits(param1);
	default:
		return NOT_IMPLEMENTED;
	}
}
