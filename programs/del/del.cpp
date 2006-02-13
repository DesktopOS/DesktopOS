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

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");
	char buf[256];
	char buf2[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	if (argc < 2)
		c->Write("Usage: del filename\n\n");
	else
	{
		for (int i=1; i<argc; i++)
		{
			Object* keyb = Open("/System/Devices/Keyboard");
			c->Write("Are you sure you want to delete '");
			c->Write(argv[i]);
			c->Write("'? ");
			keyb->Read(buf2);
			if (CompareString(buf2, "Y") || CompareString(buf2, "y"))
			{
				Status err = Delete(argv[i]);
				if (err == DIRECTORY_NOT_EMPTY)
					c->Write("Directory not empty\n\n");
				else if (err == FILE_NOT_FOUND)
					c->Write("File not found\n\n");
				else if (err != OK)
					c->Write("Access denied\n\n");
			}
		}
	}
}
