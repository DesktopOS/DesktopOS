/***************************************************************
* Desktop Advanced Operating System
* device_manager.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0016
***************************************************************/

#include "device_manager.h"

extern _string string;
_device_manager device_manager;

void _device_manager::start()
{
	/* Creates the `/drivers' directory. */
	_adfs dev;
	char _name[256];
	string.copy("/drivers", _name);
	dev.name = _name;
	dev.attributes = DIRECTORY | READ_ONLY;
	dev.create();
}

void _device_manager::_init(_adfs* ptr)
{
	/* Adds `/drivers' to the name, and calls the driver's custom
		init function. */
	char _name[256];
	string.combine("/drivers/", ptr->name, _name);
	ptr->name = _name;
	ptr->create();
	ptr->request("init", ptr, 0, 0, 0);
}

void _device_manager::_start(_adfs* ptr)
{
	/* Adds the DRV_STARTED flag and calls the driver's custom
		start routine. */
	ptr->attributes |= DRV_STARTED;
	ptr->save();
	ptr->request("start", ptr, 0, 0, 0);
}

void _device_manager::_stop(_adfs* ptr)
{
	/* Removes the DRV_STARTED flag and calls the driver's custom
		stop routine. */
	ptr->attributes ^=DRV_STARTED;
	ptr->save();
	ptr->request("stop", ptr, 0, 0, 0);
}

void ns_device_manager::request(char* req, _adfs* ptr, char* arg1, int arg2, int arg3)
{
	/* Request handler. */
	if(string.compare(req, "start"))
		device_manager.start();
	if(string.compare("_init", req))
		device_manager._init(ptr);
	if(string.compare("_start", req))
		device_manager._start(ptr);
	if(string.compare("_stop", req))
		device_manager._stop(ptr);
}