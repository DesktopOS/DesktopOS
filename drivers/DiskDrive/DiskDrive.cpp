/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* IDE controller driver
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
	Device* ide = (Device*)Ob::Open("/System/Devices/Layered/Primary IDE");
	if (!ide)
	{
		new Driver("/Boot Disk/Desktop/Drivers/Ide", DONT_OPEN);
		ide = (Device*)Ob::Open("/System/Devices/Layered/Primary IDE");
		if (!ide)
			return Ps::GetError();
	}
	Device* hdd = new Device("/System/Devices/Hard Disk", driver);
	if (!hdd)
		return Ps::GetError();
	hdd->Attach(ide, ATTACH_BOTTOM);
	hdd->canHaveChildren = true;
	
	HddInfo* info = new HddInfo;
	hdd->extra = info;
	info->drive = 0;
	return OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, int length, unsigned start)
{
	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	IoReadNextDevice(ioreq, buffer, length / 512, start / 512);
	IoControlNextDevice(ioreq, IDE_READ, info->drive, (unsigned)buffer, length / 512, start / 512);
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
