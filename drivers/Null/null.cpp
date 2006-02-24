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

extern "C" void AddDevice();
extern "C" Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length);
extern "C" Status Write(IoRequest* ioreq, char* text, int start);

Driver* driver;

extern "C" void InitializeDriver(Driver* drv)
{
	driver = drv;
	AddDevice();
}

void AddDevice()
{
	Device* null = new Device("/System/Devices/Null", driver);
	null->size = 1;
}

Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length)
{
	IoReadNextDevice(ioreq, buffer, start, length);
	buffer[0] = 0;
	return OK;
}

Status Write(IoRequest* ioreq, char* text, int start)
{
	IoWriteNextDevice(ioreq, text, start);
	return OK;
}
