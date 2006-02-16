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

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");
	char buf[256];
	char* path = new char[1024];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	if (argc < 2)
		c->Write("Usage: kill processid\n\n");
	else
	{
		for (int i=1; i<argc; i++)
		{
			char path[256];
			CopyString(path, "/System/Processes/", 1024);
			ConcatenateString(path, argv[i], 1024);
			Process* obj = (Process*)Open(path, false);
			if (!obj)
				c->Write("Invalid process specified\n\n");
			else if (obj->GetType() != PROCESS)
				c->Write("Not a process\n\n");
			else
				obj->Terminate();
		}
	}

	delete path;
}
