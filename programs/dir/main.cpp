/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* List directory contents
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Device* c = (Device*)Open("/Devices/Console");
	char buf[256];
	char buf2[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);

	GetArguments(buf);
	if (buf[0] != 0)
	{
		if (ChangeDirectory(buf) != OK)
		{
			c->Write("Directory not found\n\n");
			GetCurrentProcess()->Terminate();
		}
	}
	GetCurrentDirectory(buf);

	Object* dir = Open(buf, false);
	c->Write("Listing of files in '");
	c->Write(buf);
	c->Write("'\n\n");
	ObjectInfo info;
	while (dir->GetNextChild(&info))
	{
		PadString(info.name, buf, 20);
		c->Write(buf);
		c->Write("     ");
		if (info.type == FILE)
			c->Write("File");
		else if (info.type == DEVICE)
			c->Write("Device");
		else
			c->Write("System");
		c->Write("\n");
	}
	c->Write("\n");
	GetCurrentProcess()->Terminate();
}
