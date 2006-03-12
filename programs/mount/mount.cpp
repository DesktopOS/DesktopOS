/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Mount filesystem
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");	
	if (argc < 4)
		c->Write("Usage: mount drive directory filesystem\n\n");
	else
	{
		Device* drive = (Device*)Open(argv[1]);
		Status ret = Mount(drive, argv[2], argv[3]);
		if (ret == NOT_FOUND)
			c->Write("Could not find drive, directory, and/or filesystem\n\n");
		else if (ret == NOT_A_FILESYSTEM)
		{
			c->Write(argv[3]);
			c->Write(" is not a filesystem\n\n");
		}
		else if (ret == INCORRECT_TYPE)
		{
			c->Write(argv[1]);
			c->Write(" is not a drive\n\n");
		}
		else if (ret == INVALID_FILESYSTEM)
		{
			c->Write(argv[1]);
			c->Write(" does not contain a ");
			c->Write(argv[3]);
			c->Write(" file system\n\n");
		}
		else if (ret != OK)
			c->Write("Unknown error\n\n");
	}
}
