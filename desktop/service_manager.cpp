/***************************************************************
* Desktop Advanced Operating System
* service_manager.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0003
***************************************************************/

#include "service_manager.h"

void _service_manager::start_srvman()
{
	/* This is the function used to start the service manager. */
	_adfs srv_dir;
	char _name[256];
	
	/* Create the '/services' directory */
	string.copy("/services", _name);
	srv_dir.name = _name;
	srv_dir.attributes = DIRECTORY;
	srv_dir.create();
}

void _adfs::start()
{
	/* This function is used to start services. */
	char _name[256];
	
	/* If it's not a service... */
	if(!(attributes & SERVICE))
	{
		_adfs devman;
		string.copy("/services/Device Manager", _name);
		devman.name = _name;
		devman.open();
		/* call the Device Manager. */
		devman.request("_start", this, 0, 0, 0);
	}
	else
	{
		/* Mark the service as started, and call its custom start
			handler. */
		attributes |= SRV_STARTED;
		save();
		request("start", this, 0, 0, 0);
	}
}

void _adfs::stop()
{
	/* Used to stop a service */
	char _name[256];
	
	/* If it's not a service... */
	if(!(attributes & SERVICE))
	{
		_adfs devman;
		string.copy("/services/Device Manager", _name);
		devman.name = _name;
		devman.open();
		/* call the Device Manager. */
		devman.request("_stop", this, 0, 0, 0);
	}
	else
	{
		/* Mark the service as started, then call its custom stop
			routine. */
		attributes ^= SRV_STARTED;
		save();
		request("stop", this, 0, 0, 0);
	}
}

void _adfs::init()
{
	/* Used to initialize a service */
	char _name[256];
	
	/* If it's not a driver, it's a service. */
	if (!(attributes & DRIVER))
		attributes |= SERVICE;
	
	/* If it's not a service... */
	if(!(attributes & SERVICE))
	{
		_adfs devman;
		string.copy("/services/Device Manager", _name);
		devman.name = _name;
		devman.open();
		/* call the Device Manager. */
		devman.request("_init", this, 0, 0, 0);
	}
	else
	{
		/* Add the prefix '/services/' to its name. */
		string.combine("/services/", name, _name);
		name = _name;
		/* Create the object. */
		create();
		/* Call its custom init routine. */
		request("init", this, 0, 0, 0);
	}
}