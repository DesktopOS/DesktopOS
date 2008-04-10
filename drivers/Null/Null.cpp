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
		return STATUS_OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	IoReadNextDevice(ioreq, buffer, length, start);
	buffer[0] = 0;
	return STATUS_OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	IoWriteNextDevice(ioreq, buffer, length, start);
	return STATUS_OK;
}
