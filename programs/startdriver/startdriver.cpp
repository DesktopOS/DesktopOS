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
	
	if (argc < 2)
	{
		c->Write("Usage: startdriver filename\n");
		c->Write("Loads a driver, specified by 'filename'. You can specify multiple drivers to load.\n\n");
	}
	else
	{
		for (int i=1; i<argc; i++)
		{
			Driver* driver = new Driver(argv[i]);
			driver->GetName(buf);
			driver->Close();
			c->Write(buf);
			c->Write(" loaded\n");
		}
		c->Write("\n");
	}
}
