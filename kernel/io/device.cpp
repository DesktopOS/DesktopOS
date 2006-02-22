/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Device::Device(char* name, Driver* driver)
: Object(name)
{
	type = DEVICE;
	canHaveChildren = false;
	this->driver = driver;
}

Status Device::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	if (driver->control)
		return driver->control(this, code, param1, param2, param3, param4);
	return NOT_IMPLEMENTED;
}

Object* Device::Query(void* object, QueryType type, unsigned char* buffer, int start, int length)
{
	if (driver->query)
		return driver->query(this, object, type, buffer, start, length);
	return 0;
}

Status Device::Read(unsigned char* buffer, int start, int length)
{
	if (driver->read)
		return driver->read(this, buffer, start, length);
	return NOT_IMPLEMENTED;
}

Status Device::Write(const char* text, int start, int length)
{
	if (driver->write)
		return driver->write(this, text, start, length);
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
