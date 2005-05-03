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
	char buf[256];

	c->Write("Directory listing of '");
	dir->GetName(buf);
	c->Write(buf);
	c->Write("'\n\n");
	GetCurrentProcess()->Terminate();
}
