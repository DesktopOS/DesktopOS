/*, unsigned int, unsigned int, unsigned int, unsigned int***************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <io.h>
using namespace Kernel;

extern ObjectStore object[512];

void Device::GetObjectHandler(ObjectHandler handler)
{
	handler.open = open;
	handler.control = control;
}

void Device::open(int id)
{
}

void Device::control(int id, int request, unsigned int param1, unsigned int param2, unsigned int param3, unsigned int param4)
{
	if (request == DEVICE_REGISTER_DRIVER)
	{
		object[id].data1 = (unsigned int*)param1;
		void (*func)(int, int, unsigned, unsigned, unsigned, unsigned) = param1;
		func(id, DEVICE_REGISTER_DRIVER);
	}
}
