/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Device driver manager
* Desktop Core Component
****************************************/

#include <debug.h>
#include <io.h>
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

int Device::Control(int code, int param1, int param2, int param3, int param4, int param5)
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
			return current->driver->control(&ioreq, code, param1, param2, param3, param4, param5);
		}
		++(ioreq.currentDevice);
	}
	return STATUS_NOT_IMPLEMENTED;
}

fileoffset Device::Query(void* object, QueryType type, void* buffer, fileoffset length, fileoffset start)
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
			return current->driver->query(&ioreq, object, type, buffer, length, start);
		}
		++(ioreq.currentDevice);
	}
	return STATUS_NOT_IMPLEMENTED;
}

fileoffset Device::Read(char* buffer, fileoffset length, fileoffset start)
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
			return current->driver->read(&ioreq, buffer, length, start);
		}
		++(ioreq.currentDevice);
	}
	return STATUS_NOT_IMPLEMENTED;
}

fileoffset Device::Write(const char* buffer, fileoffset length, fileoffset start)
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
			return current->driver->write(&ioreq, buffer, length, start);
		}
		++(ioreq.currentDevice);
	}
	return STATUS_NOT_IMPLEMENTED;
}

Status Device::Attach(Device* filter, AttachPosition position)
{
	if (!filter)
		return INVALID_OBJECT_POINTER;
	if (filter->type != DEVICE)
		return STATUS_INCORRECT_TYPE;

	if (position == ATTACH_BOTTOM)
		stack.push_back(filter);
	else
		stack.push_front(filter);
	return STATUS_OK;
}

Status Kernel::SysAttachDevice(unsigned attachToHandle, unsigned filterHandle, AttachPosition position)
{
	Device* attachTo = (Device*)GetObjectFromHandle(attachToHandle);
	Device* filter = (Device*)GetObjectFromHandle(filterHandle);
	if (!attachTo || !filter)
		return STATUS_INVALID_HANDLE;
	if (attachTo->type != DEVICE || filter->type != DEVICE)
		return STATUS_INCORRECT_TYPE;

	if (position == ATTACH_BOTTOM)
		attachTo->stack.push_back(filter);
	else
		attachTo->stack.push_front(filter);
	return STATUS_OK;
}

int Kernel::SysControlDevice(int handle, int code, int param1, int param2, int param3, int param4, int param5)
{
	Device* device;
	if ((device = (Device*)GetObjectFromHandle(handle)) && device->type == DEVICE)
		return device->Control(code, param1, param2, param3, param4, param5);
	else
		return STATUS_INVALID_HANDLE;
}

int Kernel::IoControlNextDevice(IoRequest* ioreq, int code, int param1, int param2, int param3, int param4, int param5)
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
			int ret = current->driver->control(ioreq, code, param1, param2, param3, param4, param5);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return STATUS_NOT_IMPLEMENTED;
}

fileoffset Kernel::IoReadNextDevice(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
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
			fileoffset ret = current->driver->read(ioreq, buffer, length, start);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return STATUS_NOT_IMPLEMENTED;
}

fileoffset Kernel::IoQueryNextDevice(IoRequest* ioreq, void* object, QueryType type, void* buffer, fileoffset length, fileoffset start)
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
			fileoffset ret = current->driver->query(ioreq, object, type, buffer, length, start);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return 0;
}

fileoffset Kernel::IoWriteNextDevice(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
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
			fileoffset ret = current->driver->write(ioreq, buffer, length, start);
			ioreq->currentDevice = cDevice;
			ioreq->device = *(ioreq->currentDevice);
			return ret;
		}
		++(ioreq->currentDevice);
	}
	ioreq->currentDevice = cDevice;
	return STATUS_NOT_IMPLEMENTED;
}
