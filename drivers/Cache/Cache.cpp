/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Null driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
using namespace Kernel;

Status Reset();

struct CacheInfo
{
	char buffer[1457664];
	bool hasRead[2847];
};

Device *layer;
volatile CacheInfo* info;


DriverExport Status InitializeDriver(Driver* drv)
{
	layer = new Device("/System/Devices/Layered/Cache", drv);
	if (!layer)
		return Ps::GetError();
	layer->extra = new CacheInfo;
	info = (CacheInfo*)(layer->extra);
	for (int i=0; i<2847; i++)
		info->hasRead[i] = false;
	return STATUS_OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	if (((start % 512) != 0) || ((length % 512) != 0))
		return IoReadNextDevice(ioreq, buffer, length, start);

	int bufoffset = 0;
	for (fileoffset i = start/512; i < start/512 + length/512; i++)
	{
		if (info->hasRead[i])
			memcpy(buffer + bufoffset, (void*)(info->buffer + start + bufoffset), 512);
		else
		{
			IoReadNextDevice(ioreq, buffer + bufoffset, 512, start + bufoffset);
			memcpy((void*)(info->buffer + start + bufoffset), buffer + bufoffset, 512);
			info->hasRead[i] = true;
		}
		bufoffset += 512;
	}
	return STATUS_OK;
}

DriverExport Status Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	if (((start % 512) != 0) || ((length % 512) != 0))
		return IoWriteNextDevice(ioreq, buffer, length, start);

	int bufoffset = 0;
	for (fileoffset i = start/512; i < start/512 + length/512; i++)
	{
		info->hasRead[i] = true;
			memcpy((void*)(info->buffer + start + bufoffset), buffer + bufoffset, 512);
		bufoffset += 512;
	}
	return IoWriteNextDevice(ioreq, buffer, length, start);
}

Status Reset()
{
	for (int i=0; i<2847; i++)
		info->hasRead[i] = false;
	return STATUS_OK;
}

DriverExport Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	Status ret = IoControlNextDevice(ioreq, code, param1, param2, param3, param4);
	if (ret == NOT_IMPLEMENTED)
	{
		switch (code)
		{
		case CACHE_RESET:
			return Reset();
		default:
			return NOT_IMPLEMENTED;
		}
	}
	return ret;
}
