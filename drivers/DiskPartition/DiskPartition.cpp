/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
*
* IDE controller driver
* Desktop Core Driver
****************************************/

#include <driver.h>
#include <kernel.h>
#include <io.h>
#include <process.h>
using namespace Kernel;

struct PartInfo
{
	Device* hdd;
	PartitionType type;
	unsigned start;
	unsigned size;
};


DriverExport Status InitializeDriver(Driver* driver)
{
	Device* hdd = (Device*)Open("/System/Devices/Hard Disk");
	if (!hdd)
	{
		CreateDriver("/Boot Disk/Desktop/Drivers/DiskDrive", DONT_OPEN);
		hdd = (Device*)Open("/System/Devices/Hard Disk");
		if (!hdd)
			return GetError();
	}

	PartInfo* info;
	Device* part;

	char partNum = '1';
	char bootsect[512];
	char partName[] = "/System/Devices/Hard Disk/Partition x";
	hdd->Read(bootsect, 512, 0);

	for (int i = 0x1be; i < 0x1fe; i += 0x10)
	{
		if (bootsect[i + 4])
		{
			partName[36] = partNum;
			part = new Device(partName, driver);
			if (!part)
				return GetError();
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
	return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest* ioreq, char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	PartInfo* info = (PartInfo*)(ioreq->device->extra);
	RETURN_FAILURE(IoReadNextDevice(ioreq, buffer, length, start));
	return info->hdd->Read(buffer, length, start + info->start * 512);
}

DriverExport fileoffset Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	PartInfo* info = (PartInfo*)(ioreq->device->extra);
	return IoWriteNextDevice(ioreq, buffer, length, start + info->start * 512);
}
