/*, unsigned int, unsigned int, unsigned int, unsigned int***************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <io.h>
#include <const.h>
using namespace Kernel;

/*extern ObjectStore object[512];

void Device::GetObjectHandler(ObjectHandler handler)
{
	handler.open = open;
	handler.control = control;
}

void Device::open(int id)
{
	object[id].data4 = defaultHandler;
}

int Device::control(int id, int request, unsigned int param1, unsigned int param2, unsigned int param3, int (*param4)(int, int, unsigned, unsigned, unsigned))
{
	if (request == DEVICE_REGISTER_DRIVER)
	{
		object[id].data4 = param4;
		return param4(id, DEVICE_REGISTER_DRIVER, 0, 0, 0);
	}
	else if (request == DEVICE_UNREGISTER_DRIVER)
	{
		object[id].data4 = defaultHandler;
		return STATUS_OK;
	}
	else
	{
		return param4(id, request, param1, param2, param3);
	}
}

int Device::defaultHandler(int id, int request, unsigned int param1, unsigned int param2, unsigned int param3)
{
	return STATUS_NO_DRIVER_REGISTERED;
}*/
