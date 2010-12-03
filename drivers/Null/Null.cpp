/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
*
* Null driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
#include <io.h>
#include <process.h>
using namespace Kernel;


DriverExport Status InitializeDriver(Driver* drv)
{
	Device* nullDevice = new Device("/System/Devices/Null", drv);
	if (!nullDevice)
		return GetError();
	else
		return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	buffer[0] = 0;
	return IoReadNextDevice(ioreq, buffer, length, start);
}

DriverExport fileoffset Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	return IoWriteNextDevice(ioreq, buffer, length, start);
}
