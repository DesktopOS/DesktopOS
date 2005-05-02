/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <io.h>
#include <ob.h>
#include <const.h>
using namespace Kernel;

Device::Device(char* name)
: Object(name)
{
	type = DEVICE;
}

Status Device::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	return NOT_IMPLEMENTED;
}

Status Io::Control(unsigned handle, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	Device* device;
	if ((device = (Device*)Ob::GetObjectFromHandle(handle)) && device->type == DEVICE)
		return device->Control(code, param1, param2, param3, param4);
	else
		return INVALID_HANDLE;
}

Status Io::AddDriver(void(*address)())
{
	address();
}
