/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace std;

Device::Device(const char* name, Driver* driver)
: Object(name)
{
	type = DEVICE;
	canHaveChildren = false;
	this->driver = driver;
	stack.push_front(this);
}

Status Device::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	IoRequest ioreq;
	ioreq.currentDevice = stack.begin();
	ioreq.mainDevice = this;
	
	while (ioreq.currentDevice != ioreq.mainDevice->stack.end())
	{
		Device* current = *(ioreq.currentDevice);
		if (current->driver->control)
		{
			ioreq.device = current;
			return current->driver->control(&ioreq, code, param1, param2, param3, param4);
		}
		++(ioreq.currentDevice);
	}
	return NOT_IMPLEMENTED;
}

Object* Device::Query(void* object, QueryType type, char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	IoRequest ioreq;
	ioreq.currentDevice = stack.begin();
	ioreq.mainDevice = this;
	
	while (ioreq.currentDevice != ioreq.mainDevice->stack.end())
	{
		Device* current = *(ioreq.currentDevice);
		if (current->driver->query)
		{
			ioreq.device = current;
			return current->driver->query(&ioreq, object, type, buffer, length, flags, start);
		}
		++(ioreq.currentDevice);
	}
	return 0;
}

Status Device::Read(char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	IoRequest ioreq;
	ioreq.currentDevice = stack.begin();
	ioreq.mainDevice = this;
	
	while (ioreq.currentDevice != ioreq.mainDevice->stack.end())
	{
		Device* current = *(ioreq.currentDevice);
		if (current->driver->read)
		{
			ioreq.device = current;
			return current->driver->read(&ioreq, buffer, length, flags, start);
		}
		++(ioreq.currentDevice);
	}
	return NOT_IMPLEMENTED;
}

Status Device::Write(const char* text, int start, int length)
{
	IoRequest ioreq;
	ioreq.currentDevice = stack.begin();
	ioreq.mainDevice = this;
	
	while (ioreq.currentDevice != ioreq.mainDevice->stack.end())
	{
		Device* current = *(ioreq.currentDevice);
		if (current->driver->write)
		{
			ioreq.device = current;
			return current->driver->write(&ioreq, text, start, length);
		}
		++(ioreq.currentDevice);
	}
	return NOT_IMPLEMENTED;
}

Status Device::Attach(Device* filter, AttachPosition position)
{
	if (!filter)
		return INVALID_OBJECT_POINTER;
	if (filter->type != DEVICE)
		return INCORRECT_TYPE;

	if (position == ATTACH_BOTTOM)
		stack.push_back(filter);
	else
		stack.push_front(filter);
	return OK;
}

Status Kernel::IoAttachDeviceByHandle(unsigned attachToHandle, unsigned filterHandle, AttachPosition position)
{
	Device* attachTo = (Device*)Ob::GetObjectFromHandle(attachToHandle);
	Device* filter = (Device*)Ob::GetObjectFromHandle(filterHandle);
	if (!attachTo || !filter)
		return INVALID_HANDLE;
	if (attachTo->type != DEVICE || filter->type != DEVICE)
		return INCORRECT_TYPE;

	if (position == ATTACH_BOTTOM)
		attachTo->stack.push_back(filter);
	else
		attachTo->stack.push_front(filter);
	return OK;
}

Status Io::Control(unsigned handle, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	Device* device;
	if ((device = (Device*)Ob::GetObjectFromHandle(handle)) && device->type == DEVICE)
		return device->Control(code, param1, param2, param3, param4);
	else
		return INVALID_HANDLE;
}

Status Kernel::IoControlNextDevice(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	if (ioreq->currentDevice == ioreq->mainDevice->stack.end())
		Panic("Past end of device stack");
	
	list<Device*>::iterator cDevice = ioreq->currentDevice;
	++(ioreq->currentDevice);
	
	while (ioreq->currentDevice != ioreq->mainDevice->stack.end())
	{
		Device* current = *(ioreq->currentDevice);
		if (current->driver->control)
		{
			ioreq->device = current;
			Status ret = current->driver->control(ioreq, code, param1, param2, param3, param4);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return NOT_IMPLEMENTED;
}

Status Kernel::IoReadNextDevice(IoRequest* ioreq, char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	if (ioreq->currentDevice == ioreq->mainDevice->stack.end())
		Panic("Past end of device stack");
	
	list<Device*>::iterator cDevice = ioreq->currentDevice;
	++(ioreq->currentDevice);
	
	while (ioreq->currentDevice != ioreq->mainDevice->stack.end())
	{
		Device* current = *(ioreq->currentDevice);
		if (current->driver->read)
		{
			ioreq->device = current;
			Status ret = current->driver->read(ioreq, buffer, length, flags, start);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return NOT_IMPLEMENTED;
}

Object* Kernel::IoQueryNextDevice(IoRequest* ioreq, void* object, QueryType type, char* buffer, fileoffset length, unsigned flags, fileoffset start)
{
	if (ioreq->currentDevice == ioreq->mainDevice->stack.end())
		Panic("Past end of device stack");
	
	list<Device*>::iterator cDevice = ioreq->currentDevice;
	++(ioreq->currentDevice);
	
	while (ioreq->currentDevice != ioreq->mainDevice->stack.end())
	{
		Device* current = *(ioreq->currentDevice);
		if (current->driver->query)
		{
			ioreq->device = current;
			Object* ret = current->driver->query(ioreq, object, type, buffer, length, flags, start);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return 0;
}

Status Kernel::IoWriteNextDevice(IoRequest* ioreq, const char* text, int start, int length)
{
	if (ioreq->currentDevice == ioreq->mainDevice->stack.end())
		Panic("Past end of device stack");
	
	list<Device*>::iterator cDevice = ioreq->currentDevice;
	++(ioreq->currentDevice);
	
	while (ioreq->currentDevice != ioreq->mainDevice->stack.end())
	{
		Device* current = *(ioreq->currentDevice);
		if (current->driver->write)
		{
			ioreq->device = current;
			Status ret = current->driver->write(ioreq, text, start, length);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return NOT_IMPLEMENTED;
}
