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
	Object* dir = GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory();
	ChangeDirectory(dir);
	char buf[256];

	c->Write("Directory listing of '");
	dir->GetName(buf);
	c->Write(buf);
	c->Write("'\n\n");
	ObjectInfo info;
	while (dir->GetNextChild(&info))
	{
		switch (info.type)
		{
		case OBJECT:
			c->Write("OBJECT  ");
			break;
		case DEVICE:
			c->Write("DEVICE  ");
			break;
		case TIMER:
			c->Write("TIMER   ");
			break;
		case THREAD:
			c->Write("THREAD  ");
			break;
		case PROCESS:
			c->Write("PROCESS ");
		}
		c->Write("          ");
		c->Write(info.name);
		c->Write("\n");
	}
	c->Write("\n");
	GetCurrentProcess()->Terminate();
}
