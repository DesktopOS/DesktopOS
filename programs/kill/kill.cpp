/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* View object information
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/System/Devices/Console");
	char buf[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	GetArguments(buf);
	if (buf[0] == 0)
		c->Write("Usage: kill processid\n\n");
	else
	{
		char path[256];
		CopyString(path, "/System/Processes/");
		ConcatenateString(path, buf);
		Process* obj = (Process*)Open(path, false);
		if (!obj)
			c->Write("Invalid process specified\n\n");
		else if (obj->GetType() != PROCESS)
			c->Write("Not a process\n\n");
		else
			obj->Terminate();
	}
	GetCurrentProcess()->Terminate();
}
