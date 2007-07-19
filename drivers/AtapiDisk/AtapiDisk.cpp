/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* ATAPI disk driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
using namespace Kernel;

typedef struct
{
	int drive;
} HddInfo;


DriverExport Status InitializeDriver(Driver* driver)
{
	Device* ide = (Device*)Ob::Open("/System/Devices/Layered/Secondary IDE");
	if (!ide)
	{
		new Driver("/Boot Disk/Desktop/Drivers/Ide", DONT_OPEN);
		ide = (Device*)Ob::Open("/System/Devices/Layered/Secondary IDE");
		if (!ide)
			return Ps::GetError();
	}
	Device* drv = new Device("/System/Devices/CD-ROM", driver);
	if (!drv)
		return Ps::GetError();
	drv->Attach(ide, ATTACH_BOTTOM);
	drv->canHaveChildren = true;
	
	HddInfo* info = new HddInfo;
	drv->extra = info;
	info->drive = 0;
	return OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, int length, unsigned start)
{
	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	IoReadNextDevice(ioreq, buffer, length / 2048, start / 2048);
	IoControlNextDevice(ioreq, ATAPI_READ, info->drive, (unsigned)buffer, length / 2048, start / 2048);
	return OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* text, int start, int length)
{
/*	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	if (length < 1)
		length = 1;
	IoControlNextDevice(ioreq, IDE_WRITE, info->drive, (unsigned)text, start, length);
*/
	IoWriteNextDevice(ioreq, text, start / 512, length / 512);
	return OK;
}

DriverExport Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	return IoControlNextDevice(ioreq, code, param1, param2, param3, param4);
}
