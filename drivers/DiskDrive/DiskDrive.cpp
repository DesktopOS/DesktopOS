/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
*
* IDE controller driver
* Desktop Core Driver
****************************************/

#include <const.h>
#include <driver.h>
#include <kernel.h>
#include <io.h>
#include <process.h>
using namespace Kernel;

typedef struct
{
	int drive;
} HddInfo;


DriverExport Status InitializeDriver(Driver* driver)
{
	Device* ide = (Device*)Open("/System/Devices/Layered/Primary IDE");
	if (!ide)
	{
		CreateDriver("/Boot Disk/Desktop/Drivers/Ide", DONT_OPEN);
		ide = (Device*)Open("/System/Devices/Layered/Primary IDE");
		if (!ide)
			return GetError();
	}
	Device* hdd = new Device("/System/Devices/Hard Disk", driver);
	if (!hdd)
		return GetError();
	hdd->Attach(ide, ATTACH_BOTTOM);
	hdd->canHaveChildren = true;

	HddInfo* info = new HddInfo;
	hdd->extra = info;
	info->drive = 0;
	return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	RETURN_FAILURE(IoReadNextDevice(ioreq, buffer, length / 512, start / 512));
	return IoControlNextDevice(ioreq, IDE_READ, info->drive, (int)buffer, length / 512, start / 512);
}

DriverExport fileoffset Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
/*	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	if (length < 1)
		length = 1;
	IoControlNextDevice(ioreq, IDE_WRITE, info->drive, (unsigned)text, start, length);
*/
	return IoWriteNextDevice(ioreq, buffer, length, start);
}
