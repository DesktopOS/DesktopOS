/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <list>
using namespace Desktop;

int main()
{
	new Driver("/Floppy Disk/Desktop/Drivers/Test");
	Device* log = (Device*)Open("/System/Devices/Layered/Logger");
	Device* key = (Device*)Open("/System/Devices/Keyboard");
	key->Attach(log);
}
