/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* List directory contents
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

void ListDirectory(Device* c);

int main(int argc, char* argv[])
{
	Device* c = (Device*)Open("/System/Devices/Console");
	char buf[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);

	if (argc > 1)
	{
		for (int i=1; i<argc; i++)
		{
			if (ChangeDirectory(argv[i]) != OK)
				c->Write("Directory not found\n\n");
			else
				ListDirectory(c);
			ChangeDirectory(buf);
		}
	}
	else
		ListDirectory(c);
}

void ListDirectory(Device* c)
{
	char buf[256];
	char buf2[256];
	GetCurrentDirectory(buf);

	Object* dir = Open(buf, false);
	c->Write("\nListing of files in '");
	c->Write(buf);
	c->Write("'\n\n");
	ObjectInfo info;
	while (dir->GetNextChild(&info))
	{
		PadString(info.name, buf, 20);
		c->Write(buf);
		c->Write("     ");
		if (info.type == DEVICE)
			c->Write("Device");
		else
			c->Write("Object");
		c->Write("\n");
	}
	c->Write("\n");
}
