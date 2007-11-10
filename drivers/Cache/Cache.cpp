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

typedef struct
{
	char buffer[1457664];
	bool hasRead[2847];
} CacheInfo;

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
	Object* c = Ob::Open("/System/Devices/Console");
	c->Write("Cache loaded");
	return OK;
}

DriverExport Status Read(IoRequest* ioreq, char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	if (start % 512 != 0)
		Panic("CACHE", start);
	if (info->hasRead[start / 512])
		memcpy(buffer, (void*)(info->buffer + start), 512);
	else
	{
		IoReadNextDevice(ioreq, buffer, length, flags, start);
		memcpy((void*)(info->buffer + start), buffer, 512);
		info->hasRead[start / 512] = true;
	}
	return OK;
}

Status Reset()
{
	for (int i=0; i<2847; i++)
		info->hasRead[i] = false;
	return OK;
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
