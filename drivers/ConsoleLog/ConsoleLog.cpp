/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Console log driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
using namespace Kernel;


DriverExport Status InitializeDriver(Driver* drv)
{
	Device* dev = new Device("/System/Devices/Layered/ConsoleLog", drv);
	if (!dev)
		return Ps::GetError();
	else
		return STATUS_OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	IoReadNextDevice(ioreq, buffer, length, start);
	return STATUS_OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	//DbgPrintf("%s", text);
	DbgPrintf("1234567890qwertyuiopasdfghjklzxcvbnm %s", buffer);
	IoWriteNextDevice(ioreq, buffer, length, start);
	return STATUS_OK;
}
