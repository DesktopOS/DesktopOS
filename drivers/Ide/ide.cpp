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
	unsigned short buffer[2048];
	int basePort;
	volatile IdeControl inProgress;
	short* externalBuffer;
	unsigned current, total;
} IdeInfo;

enum IdeFlags
{
	BSY = 0x80
};

Device *ideChannel1, *ideChannel2;

void AsciiCopy(char* dest, const unsigned short* src, int size);
void CheckBusy(Device* device);
void GenericInterrupt(Device* device);
Status Identify(Device* device, DriveInformation* driveInfo, unsigned drive);
Status IdeRead(Device* device, unsigned drive, char* buffer, int number, unsigned sector);
void InterruptChannel1();
void InterruptChannel2();


DriverExport Status InitializeDriver(Driver* driver)
{
	Device* ide1 = new Device("/System/Devices/Layered/Primary IDE", driver);
	if (!ide1)
		return Ps::GetError();
	IdeInfo* info = new IdeInfo;
	ide1->extra = info;
	ideChannel1 = ide1;
	info->basePort = 0x1f0;
	info->inProgress = (IdeControl)0;
	Io::RegisterInterrupt(46, &InterruptChannel1);

	Device* ide2 = new Device("/System/Devices/Layered/Secondary IDE", driver);
	if (!ide2)
		return Ps::GetError();
	info = new IdeInfo;
	ide2->extra = info;
	ideChannel2 = ide2;
	info->basePort = 0x170;
	info->inProgress = (IdeControl)0;
	Io::RegisterInterrupt(47, &InterruptChannel2);
	return OK;
}

DriverExport Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	switch (code)
	{
	case IDE_IDENTIFY:
		return Identify(ioreq->device, (DriveInformation*)param1, param2);
	case IDE_READ:
		return IdeRead(ioreq->device, param1, (char*)param2, param3, param4);
	default:
		return IoControlNextDevice(ioreq, code, param1, param2, param3, param4);
	}
}

void InterruptChannel1()
{
	GenericInterrupt(ideChannel1);
}

void InterruptChannel2()
{
	GenericInterrupt(ideChannel2);
}

void AsciiCopy(char* dest, const unsigned short* src, int size)
{
	int n=0;
	for (int i=0; i<size; i++)
	{
		dest[n++] = (char)(src[i] / 256);
		dest[n++] = (char)(src[i] % 256);
	}
	dest[n] = 0;
}

void CheckBusy(Device* device)
{
	IdeInfo* info = (IdeInfo*)(device->extra);
	unsigned short status = IoReadPort(info->basePort + 7);
	if (status & BSY)
		PsAddThreadWaitForObject(device);
}

void GenericInterrupt(Device* device)
{
	IdeInfo* info = (IdeInfo*)(device->extra);
	switch (info->inProgress)
	{
	case IDE_IDENTIFY:
		for (int i=0; i<256; i++)
			info->buffer[i] = IoReadPort16(info->basePort);
		break;
	case IDE_READ:
		for (unsigned i=0; i < 256 * info->total; i++)
			info->buffer[i + info->current*256] = IoReadPort16(info->basePort);
		//info->current++;
		//if (info->current < info->total)
		//	return;
		break;
	}
	info->inProgress = (IdeControl)0;
	ObRemoveThreadWaitForObject(device);
}

Status IdeRead(Device* device, unsigned drive, char* buffer, int number, unsigned sector)
{
	IdeInfo* info = (IdeInfo*)(device->extra);
	CheckBusy(device);
	info->inProgress = IDE_READ;
	short* externalBuffer = (short*)buffer;
	info->current = 0;
	info->total = number;
	unsigned short lba1 = sector & 0xFFFF;
	unsigned short lba2 = (sector>>8 & 0xFFFF);
	unsigned short lba3 = (sector>>16 & 0xFFFF);
	unsigned char lba4 = (sector>>24 & 0xFF);

	IoWritePort(info->basePort + 2, number);
	IoWritePort(info->basePort + 3, lba1);
	IoWritePort(info->basePort + 4, lba2);
	IoWritePort(info->basePort + 5, lba3);
	IoWritePort(info->basePort + 6, 0x40 + (drive ? 0x10 : 0) + lba4);
	IoWritePort(info->basePort + 7, 0x20);
	/*Debug("ip0", info->inProgress);
	if (info->inProgress)
	{
		Debug("ip", info->inProgress);
		Debug("ADD WAIT", (unsigned)device);
		PsAddThreadWaitForObject(device);
	}*/

	while (info->inProgress);

	for (int i=0; i<256*number; i++)
		externalBuffer[i] = info->buffer[i];

	return OK;
}

Status Identify(Device* device, DriveInformation* driveInfo, unsigned drive)
{
	IdeInfo* info = (IdeInfo*)(device->extra);
	CheckBusy(device);
	info->inProgress = IDE_IDENTIFY;
	IoWritePort(info->basePort + 6, 0xA0 + (drive ? 0x10 : 0));

	if (device == ideChannel1)
	{
		IoWritePort(info->basePort + 7, 0xEC);
		if (info->inProgress)
			PsAddThreadWaitForObject(device);

		AsciiCopy(driveInfo->serial, info->buffer + 10, 10);
		AsciiCopy(driveInfo->firmware, info->buffer + 23, 4);
		AsciiCopy(driveInfo->model, info->buffer + 27, 20);

		driveInfo->cylinders = info->buffer[54];
		driveInfo->heads = info->buffer[55];
		driveInfo->sectors = info->buffer[56];
		driveInfo->bytesPerSector = 512;
		driveInfo->size = info->buffer[1] * info->buffer[3] * info->buffer[6] / 2;
		driveInfo->hardDrive = info->buffer[0] & 0x40;
		driveInfo->removable = info->buffer[0] & 0x80;
	}
	else
	{
		IoWritePort(info->basePort + 7, 0xA1);
		if (info->inProgress)
			PsAddThreadWaitForObject(device);

		AsciiCopy(driveInfo->serial, info->buffer + 10, 10);
		AsciiCopy(driveInfo->firmware, info->buffer + 23, 4);
		AsciiCopy(driveInfo->model, info->buffer + 27, 20);

		driveInfo->hardDrive = false;
		driveInfo->removable = true;
	}

	return OK;
}
