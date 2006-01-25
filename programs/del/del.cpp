/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Delete object
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/System/Devices/Console");
	char buf[256];
	char buf2[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	GetArguments(buf);
	if (buf[0] == 0)
		c->Write("Usage: del filename\n\n");
	else
	{
		Object* keyb = Open("/System/Devices/Keyboard");
		c->Write("Are you sure you want to delete '");
		c->Write(buf);
		c->Write("'? ");
		keyb->Read(buf2);
		if (CompareString(buf2, "Y") || CompareString(buf2, "y"))
		{
			Status err = Delete(buf);
			if (err == DIRECTORY_NOT_EMPTY)
				c->Write("Directory not empty\n\n");
			else if (err == FILE_NOT_FOUND)
				c->Write("File not found\n\n");
			else if (err != OK)
				c->Write("Access denied\n\n");
		}
	}
	GetCurrentProcess()->Terminate();
}
