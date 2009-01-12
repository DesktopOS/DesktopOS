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

typedef struct
{
	unsigned short buffer[2048];
	int basePort;
	volatile IdeControl inProgress;
	short* externalBuffer;
	unsigned current, total;
	Semaphore* lock;
} IdeInfo;

enum IdeFlags
{
	BSY = 0x80
};

Device *ideChannel1, *ideChannel2;

void AsciiCopy(char* dest, const unsigned short* src, int size);
Status AtapiEject(Device* device, unsigned drive);
Status AtapiRead(Device* device, unsigned drive, char* buffer, int number, unsigned sector, fileoffset* lengthOut);
void CheckBusy(Device* device);
void GenericInterrupt(Device* device);
Status Identify(Device* device, DriveInformation* driveInfo, unsigned drive);
bool IdePacket(Device* device, unsigned drive);
Status IdeRead(Device* device, unsigned drive, char* buffer, int number, unsigned sector);
void InterruptChannel1();
void InterruptChannel2();


DriverExport Status InitializeDriver(Driver* driver)
{
	Device* ide1 = new Device("/System/Devices/Layered/Primary IDE", driver);
	if (!ide1)
		return GetError();
	IdeInfo* info = new IdeInfo;
	ide1->extra = info;
	ideChannel1 = ide1;
	info->basePort = 0x1f0;
	info->inProgress = (IdeControl)0;
	info->lock = new Semaphore();
	IoRegisterInterrupt(46, &InterruptChannel1);

	Device* ide2 = new Device("/System/Devices/Layered/Secondary IDE", driver);
	if (!ide2)
		return GetError();
	info = new IdeInfo;
	ide2->extra = info;
	ideChannel2 = ide2;
	info->basePort = 0x170;
	info->inProgress = (IdeControl)0;
	info->lock = new Semaphore();
	IoRegisterInterrupt(47, &InterruptChannel2);
	return STATUS_OK;
}

DriverExport int Control(IoRequest* ioreq, int code, int param1, int param2, int param3, int param4, int param5)
{
	switch (code)
	{
	case ATAPI_EJECT:
		return AtapiEject(ioreq->device, param1);
	case ATAPI_READ:
		return AtapiRead(ioreq->device, param1, (char*)param2, param3, param4, (fileoffset*)param5);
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

Status AtapiEject(Device* device, unsigned drive)
{
	IdePacket(device, drive);
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	IdeInfo* info = (IdeInfo*)(device->extra);
	info->inProgress = ATAPI_EJECT;

	IoWritePort16(info->basePort, 0x001b);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, 0);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, 0x0002);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, 0);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, 0);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, 0);
	IoReadPort(0x376);
	PsAddThreadWaitForObject(device);
	IoReadPort(0x376);

	IoSetInterruptStatus(intr);
	info->lock->Release();
	return STATUS_OK;
}

Status AtapiRead(Device* device, unsigned drive, char* buffer, int number, unsigned sector, fileoffset* lengthOut)
{
	IdePacket(device, drive);
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	IdeInfo* info = (IdeInfo*)(device->extra);
	info->inProgress = ATAPI_READ;
	short* externalBuffer = (short*)buffer;
	info->current = 0;
	info->total = number;
	unsigned short lbaMSB = (sector>>24 & 0xFF) + (sector>>8 & 0xFF00);
	unsigned short lbaLSB = (sector>>8 & 0xFF) + (sector<<8 & 0xFF00);
	unsigned short tranMSB = (number & 0xFF00);
	unsigned short tranLSB = number & 0xFF;

	IoWritePort16(info->basePort, 0x0028);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, lbaMSB);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, lbaLSB);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, tranMSB);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, tranLSB);
	IoReadPort(0x376);
	IoWritePort16(info->basePort, 0);
	IoReadPort(0x376);
	PsAddThreadWaitForObject(device);
	IoReadPort(0x376);

	for (int i=0; i<1024*number; i++)
		externalBuffer[i] = info->buffer[i];

	IoSetInterruptStatus(intr);
	info->lock->Release();
	*lengthOut = number * 1024;
	return STATUS_OK;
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
	case ATAPI_EJECT:
		break;
	case IDE_IDENTIFY:
		for (int i=0; i<256; i++)
			info->buffer[i] = IoReadPort16(info->basePort);
		break;
	case ATAPI_READ:
		for (unsigned i=0; i < 1024 * info->total; i++)
			info->buffer[i] = IoReadPort16(info->basePort);
		break;
	case IDE_READ:
		for (unsigned i=0; i < 256 * info->total; i++)
			info->buffer[i + info->current*256] = IoReadPort16(info->basePort);
		break;
	}
	info->inProgress = (IdeControl)0;
	ObRemoveThreadWaitForObject(device);
}

bool IdePacket(Device* device, unsigned drive)
{
	IdeInfo* info = (IdeInfo*)(device->extra);
	CheckBusy(device);
	info->inProgress = (IdeControl)0xA0;

	info->lock->Wait();
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	IoWritePort(info->basePort + 1, 0);
	IoWritePort(info->basePort + 2, 0);
	IoWritePort(info->basePort + 3, 0);
	IoWritePort(info->basePort + 4, 0xFF);
	IoWritePort(info->basePort + 5, 0xFF);
	IoWritePort(info->basePort + 6, drive ? 0x10 : 0);
	IoWritePort(info->basePort + 7, 0xA0);
	while ((IoReadPort(info->basePort + 7) & 0x88) != 0x8);

	IoSetInterruptStatus(intr);
	return true;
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

	info->lock->Wait();
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	IoWritePort(info->basePort + 2, number);
	IoWritePort(info->basePort + 3, lba1);
	IoWritePort(info->basePort + 4, lba2);
	IoWritePort(info->basePort + 5, lba3);
	IoWritePort(info->basePort + 6, 0x40 + (drive ? 0x10 : 0) + lba4);
	IoWritePort(info->basePort + 7, 0x20);
	PsAddThreadWaitForObject(device);

	for (int i=0; i<256*number; i++)
		externalBuffer[i] = info->buffer[i];
	IoSetInterruptStatus(intr);
	info->lock->Release();

	return STATUS_OK;
}

Status Identify(Device* device, DriveInformation* driveInfo, unsigned drive)
{
	IdeInfo* info = (IdeInfo*)(device->extra);
	CheckBusy(device);
	info->inProgress = IDE_IDENTIFY;
	IoWritePort(info->basePort + 6, 0xA0 + (drive ? 0x10 : 0));

	info->lock->Wait();
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	if (device == ideChannel1)
	{
		IoWritePort(info->basePort + 7, 0xEC);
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
		PsAddThreadWaitForObject(device);

		AsciiCopy(driveInfo->serial, info->buffer + 10, 10);
		AsciiCopy(driveInfo->firmware, info->buffer + 23, 4);
		AsciiCopy(driveInfo->model, info->buffer + 27, 20);

		driveInfo->hardDrive = false;
		driveInfo->removable = true;
	}

	IoSetInterruptStatus(intr);
	info->lock->Release();
	return STATUS_OK;
}
