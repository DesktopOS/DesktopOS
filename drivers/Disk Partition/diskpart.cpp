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
	Device* hdd;
	PartitionType type;
	unsigned start;
	unsigned size;
} PartInfo;


DriverExport Status InitializeDriver(Driver* driver)
{
	Device* hdd = (Device*)Ob::Open("/System/Devices/Hard Disk");
	if (!hdd)
	{
		new Driver("/Floppy Disk/Desktop/Drivers/Hard Drive");
		hdd = (Device*)Ob::Open("/System/Devices/Hard Disk");
		if (!hdd)
			return Ps::GetError();
	}

	PartInfo* info;
	Device* part;
	
	char partNum = '1';
	char bootsect[512];
	char partName[] = "/System/Devices/Hard Disk/Partition x";
	hdd->Read(bootsect, 1, 0);

	for (int i = 0x1be; i < 0x1fe; i += 0x10)
	{
		if (bootsect[i + 4])
		{
			partName[36] = partNum;
			part = new Device(partName, driver);
			if (!part)
				return Ps::GetError();
			info = new PartInfo;
			part->extra = info;

			info->hdd = hdd;
			info->type = (PartitionType)bootsect[i + 4];
			unsigned s4 = bootsect[i + 0xf];
			unsigned s3 = bootsect[i + 0xe];
			unsigned s2 = bootsect[i + 0xd];
			unsigned s1 = bootsect[i + 0xc];
			info->size = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;

			s4 = bootsect[i + 0xb];
			s3 = bootsect[i + 0xa];
			s2 = bootsect[i + 0x9];
			s1 = bootsect[i + 0x8];
			info->start = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;
		}
		partNum++;
	}
	return OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, int length, unsigned start)
{
	PartInfo* info = (PartInfo*)(ioreq->device->extra);
	if (length < 1)
		length = 1;
	IoReadNextDevice(ioreq, buffer, length, start);

	info->hdd->Read(buffer, length, start + info->start);
	return OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* text, int start, int length)
{
	PartInfo* info = (PartInfo*)(ioreq->device->extra);
	return IoWriteNextDevice(ioreq, text, start + info->start, length);
}
