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
	c->Write("Directory listing of '");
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
		if (info.type == TIMER)
		{
			c->Write("          Time remaining: ");
			Timer* timer = (Timer*)Open(info.name);
			ToString(timer->GetTimeRemaining(), buf);
			c->Write(buf);
			c->Write(" msec");
		}
		if (info.type == PROCESS)
		{
			c->Write("          Image name: ");
			Process* process = (Process*)Open(info.name, false);
			process->GetProcessName(buf);
			c->Write(buf);
		}
		c->Write("\n");
	}
	c->Write("\n");
	GetCurrentProcess()->Terminate();
}
