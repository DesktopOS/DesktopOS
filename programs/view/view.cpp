/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* View file contents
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
		c->Write("Usage: view filename\n\n");
	else
	{
		Object* file = Open(buf);
		if (!file)
			c->Write("File not found\n\n");
		else
		{
			char* buffer;
			if (file->GetSize() == -1)
				buffer = new char[512];
			else
				buffer = new char[file->GetSize()+1];
			if (file->Read(buffer) != OK)
				c->Write("Only files may be viewed\n\n");
			else
			{
				c->Write(buffer);
				c->Write("\n");
			}
		}
		file->Close();
	}
	GetCurrentProcess()->Terminate();
}
