/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Delete object
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/Devices/Console");
	char buf[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	Arguments args;
	GetArguments(&args);
	if (args.numArguments == 0)
		c->Write("Usage: del filename\n\n");
	else
	{
		Status err = Delete(args.arguments);
		if (err == DIRECTORY_NOT_EMPTY)
			c->Write("Directory not empty\n\n");
		if (err == FILE_NOT_FOUND)
			c->Write("File not found\n\n");
	}
	GetCurrentProcess()->Terminate();
}
