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

Status ReadBits();
Status WriteBits(unsigned bits);


DriverExport Status InitializeDriver(Driver* drv)
{
	Device* port = new Device("/System/Devices/Parallel Port", drv);
	if (!port)
		return Ps::GetError();
	IoReadPort(0x379);
	IoWritePort(0x37a, 0);
	IoReadPort(0x379);
	return STATUS_OK;
}

Status ReadBits()
{
	return (Status)IoReadPort(0x378);
}

Status WriteBits(unsigned bits)
{
	IoWritePort(0x378, bits);
	return STATUS_OK;
}

DriverExport Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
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
