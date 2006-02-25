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
	new Driver("/Floppy Disk/Desktop/Drivers/Ide");
	Device* hdd = new Device("/System/Devices/Hard Drive", driver);
	Device* ide = (Device*)Ob::Open("/System/Devices/Layered/Primary IDE");
	hdd->Attach(ide, ATTACH_BOTTOM);
	
	HddInfo* info = new HddInfo;
	hdd->extra = info;
	info->drive = 0;
}

DriverExport Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length)
{
	HddInfo* info = (HddInfo*)(ioreq->device->extra);
	IoReadNextDevice(ioreq, buffer, start, length);

	IoControlNextDevice(ioreq, IDE_READ, info->drive, (unsigned)buffer, start/512, length/512);
	return OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* text, int start, int length)
{
	IoWriteNextDevice(ioreq, text, start, length);
}
