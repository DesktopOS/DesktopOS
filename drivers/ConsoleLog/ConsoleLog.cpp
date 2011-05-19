/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
*
* Console log driver
* Desktop Core Driver
****************************************/

#include <const.h>
#include <debug.h>
#include <kernel.h>
#include <io.h>
#include <process.h>
using namespace Kernel;


DriverExport Status InitializeDriver(Driver* drv)
{
	Device* dev = new Device("/System/Devices/Layered/ConsoleLog", drv);
	if (!dev)
		return GetError();
	else
		return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	return IoReadNextDevice(ioreq, buffer, length, start);
}

DriverExport fileoffset Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	DbgPrintf("%s", buffer);
	return IoWriteNextDevice(ioreq, buffer, length, start);
}
