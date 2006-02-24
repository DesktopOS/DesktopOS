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
extern "C" Status Write(IoRequest* ioreq, char* text, int start);

typedef struct
{
	char buffer[4096];
} TestInfo;

Device *layer, *logger;
Driver* driver;
TestInfo* info;


extern "C" void InitializeDriver(Driver* drv)
{
	driver = drv;
	AddDevice();
}

void AddDevice()
{
	layer = new Device("/System/Devices/Layered/Logger", driver);
	logger = new Device("/System/Devices/Logger", driver);
	layer->extra = new TestInfo;
	logger->size = 0;
	info = (TestInfo*)(layer->extra);
	info->buffer[0] = 0;
}

Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length)
{
	IoReadNextDevice(ioreq, buffer, start, length);
	if (ioreq->device == layer)
	{
		RtlConcatenateString(info->buffer, (char*)buffer, 4096);
		RtlConcatenateString(info->buffer, "\n", 4096);
		logger->size = Runtime::StringLength(info->buffer);
	}
	else
		RtlCopyString((char*)buffer, info->buffer, 4096);
	return OK;
}

Status Write(IoRequest* ioreq, char* text, int start)
{
	Runtime::ToUppercase((char*)text, (char*)text);
	IoWriteNextDevice(ioreq, text, start);
	return OK;
}
