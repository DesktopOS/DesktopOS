/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Null driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
using namespace Kernel;


DriverExport Status InitializeDriver(Driver* drv)
{
	Device* nullDevice = new Device("/System/Devices/Null", drv);
	if (!nullDevice)
		return Ps::GetError();
	else
		return OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	IoReadNextDevice(ioreq, buffer, length, flags, start);
	buffer[0] = 0;
	return OK;
}

DriverExport Status Write(IoRequest* ioreq, char* text, int start)
{
	IoWriteNextDevice(ioreq, text, start);
	return OK;
}
