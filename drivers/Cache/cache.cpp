/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Null driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
#include <list>
using namespace Kernel;
using namespace std;

extern "C" void AddDevice();
extern "C" Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length);
Status Reset();
extern "C" Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4);

typedef struct
{
	char buffer[1457664];
	bool hasRead[2847];
} CacheInfo;

Device *layer, *logger;
Driver* driver;
CacheInfo* info;


extern "C" void InitializeDriver(Driver* drv)
{
	driver = drv;
	AddDevice();
}

void AddDevice()
{
	layer = new Device("/System/Devices/Layered/Cache", driver);
	layer->extra = new CacheInfo;
	info = (CacheInfo*)(layer->extra);
	for (int i=0; i<2847; i++)
		info->hasRead[i] = false;
}

Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length)
{
	if (info->hasRead[start])
		Memory::Copy(info->buffer + start*512, (char*)buffer, 512);
	else
	{
		IoReadNextDevice(ioreq, buffer, start, length);
		Memory::Copy((char*)buffer, info->buffer + start*512, 512);
		info->hasRead[start] = true;
	}
	return OK;
}

Status Reset()
{
	for (int i=0; i<2847; i++)
		info->hasRead[i] = false;
	return OK;
}

Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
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
