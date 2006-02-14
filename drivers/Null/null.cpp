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
extern "C" Status Read(Object* device, unsigned char* buffer, int start, int length);
extern "C" Status Write(Object* device, char* text, int start);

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

Status Read(Object* device, unsigned char* buffer, int start, int length)
{
	buffer[0] = 0;
	return OK;
}

Status Write(Object* device, char* text, int start)
{
	return OK;
}
