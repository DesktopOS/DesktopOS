/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Load driver
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");
	char buf[256];
	char* buf2 = new char[1024];
	CopyString(buf2, "/Floppy Disk/Desktop/Drivers/", 1024);
	
	if (argc < 2)
		c->Write("Usage: startdriver filename\n\n");
	else
	{
		for (int i=1; i<argc; i++)
		{
			ConcatenateString(buf2, argv[i], 1024);
			new Driver(buf2);
			c->Write(argv[i]);
			c->Write(" loaded\n");
		}
		c->Write("\n");
	}

	delete buf2;
}
