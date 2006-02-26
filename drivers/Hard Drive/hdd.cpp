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


DriverExport void InitializeDriver(Driver* driver)
{
	Device* ide = (Device*)Ob::Open("/System/Devices/Layered/Primary IDE");
	if (!ide)
	{
		new Driver("/Floppy Disk/Desktop/Drivers/Ide");
		ide = (Device*)Ob::Open("/System/Devices/Layered/Primary IDE");
	}
	Device* hdd = new Device("/System/Devices/Hard Disk", driver);
	hdd->Attach(ide, ATTACH_BOTTOM);
	hdd->canHaveChildren = true;
	
	HddInfo* info = new HddInfo;
	hdd->extra = info;
	info->drive = 0;
}

DriverExport Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length)
{
	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	IoReadNextDevice(ioreq, buffer, start, length);

	if (length < 1)
		length = 1;
	IoControlNextDevice(ioreq, IDE_READ, info->drive, (unsigned)buffer, start, length);
	return OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* text, int start, int length)
{
/*	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	if (length < 1)
		length = 1;
	IoControlNextDevice(ioreq, IDE_WRITE, info->drive, (unsigned)text, start, length);
*/
	IoWriteNextDevice(ioreq, text, start, length);
	return OK;
}
