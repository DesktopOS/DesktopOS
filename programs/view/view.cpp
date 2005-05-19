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
	Object* c = Open("/Devices/Console");
	char buf[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	GetArguments(buf);
	if (buf[0] == 0)
		c->Write("Usage: view filename\n\n");
	else
	{
		File* file = (File*)Open(buf);
		if (!file)
			c->Write("File not found\n\n");
		else if (file->GetType() != FILE)
			c->Write("You may only view files\n\n");
		else
		{
			char* buffer = new char[file->GetSize()+1];
			file->Read(buffer);
			c->Write(buffer);
			c->Write("\n");
		}
		file->Close();
	}
	GetCurrentProcess()->Terminate();
}
