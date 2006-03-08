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

	if (argc > 1)
	{
		for (int i=1; i<argc; i++)
		{
			Status ret = ChangeDirectory(argv[i]);
			if (ret == NOT_FOUND)
				c->Write("Directory not found\n\n");
			else if (ret == NOT_A_DIRECTORY)
				c->Write("Not a directory\n\n");
			else
				ListDirectory(c);
		}
	}
	else
		ListDirectory(c);
}

void ListDirectory(Device* c)
{
	char buf[256];
	GetCurrentDirectory(buf);

	Object* dir = Open(buf, false);
	c->Write("\nListing of files in '");
	c->Write(buf);
	c->Write("'\n\n");
	ObjectInfo info;
	while (dir->GetNextChild(&info))
	{
		PadString(info.name, buf, 26);
		c->Write(buf);
		c->Write("     ");
		if (info.type == DEVICE)
			c->Write("Device               ");
		else if (info.type == PROCESS)
			c->Write("Process              ");
		else if (info.type == THREAD)
			c->Write("Thread               ");
		else if (info.type == TIMER)
			c->Write("Timer                ");
		else if (info.type == EVENT)
			c->Write("Event                ");
		else if (info.type == DRIVER)
			c->Write("Driver               ");
		else if (info.isDirectory)
			c->Write("Directory            ");
		else
			c->Write("File                 ");
		if (info.size >= 0)
		{
			ToString(info.size, buf);
			c->Write(buf);
			c->Write(" bytes");
		}
		c->Write("\n");
	}
	c->Write("\n");
}
