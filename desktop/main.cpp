/***************************************************************
* Desktop Advanced Operating System
* Advanced Kernel
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "interrupts_drv.h"
#include "interrupts.h"
#include "floppy_drv.h"
#include "disk.h"
#include "service_manager.h"
#include "adfs.h"
#include "power_drv.h"
#include "power.h"
#include "string.h"
#include "console.h"
#include "device_manager.h"
#include "console_drv.h"

object obj;

int main()
{
	/* Before we can do anything else, we nned to load the Service
		Manager. */
	service_manager::start_srvman();
	
	char name[256];

	/* Now, let's start our first service, ADFS. In this build, it
		can only read the filesystem from memory. */	
	string::copy("ADFS", name);
	obj.name = name;
	obj.request = adfs::request;
	obj.init();
	obj.start();
	
	/* Let's start the Device Manager service, which manages
		device drivers. */
	obj.attributes = 0;
	string::copy("Device Manager", name);
	obj.name = name;
	obj.request = device_manager::request;
	obj.init();
	obj.start();
	
	/* We would start the console driver now, since you want that
		running ASAP, but it requires the IO Driver and the IO
		Service, so we'll start those now. */
	attributes = 0;
	string::copy("io", name);
	obj.name = name;
	obj.attributes = DRIVER;
	obj.request = io_drv::request;
	obj.init();
	obj.start();
	
	obj.attributes = 0;
	string::copy("IO", name);
	obj.name = name;
	obj.request = io::request;
	obj.init();
	obj.start();
	
	/* The console driver is the next thing that we will want to
		start. */
	string::copy("console", name);
	obj.name = name;
	obj.attributes = DRIVER;
	obj.request = console_drv::request;
	obj.init();
	obj.start();
	
	/* Next up is our Console service, which is needed to write to
		the console (I'd say it's a fairly important service! :) */
	string::copy("Console", name);
	obj.name = name;
	obj.attributes = SERVICE | WRITE_ONLY | NO_SPECIAL_SAVE_ON_STREAM_WRITE;
	obj.request = console::request;
	obj.init();
	obj.start();
	
	/* Let's open up /devices/console and print our header. */
	string::copy("/devices/console", name);
	console.name = name;
	console.open();
	console.stream_write("Desktop Advanced Operating System\n");
	console.stream_write("Copyright (C) 2000 Andrew Harper\n");
	console.stream_write("Version 1.00.0019\n");
	
	/* Print other information. (It's a little late, but the console is
		just now up and running). */
	console.stream_write("\nStarting Service Manager...\n");
	console.stream_write("\nStarting service: ADFS...\n");
	console.stream_write("Starting service: Device Manager...\n");
	console.stream_write("Starting driver: console...\n");
	console.stream_write("Starting service: Console...\n");
	console.stream_write("\nInitial console opened on '/devices/console'.\n");
	
	/* Nothing else to do, halt computer. */
	obj.request("halt");
}