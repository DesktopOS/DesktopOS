/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Commandline Shell
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Device* c = (Device*)Open("/Devices/Console");
	Object* k = Open("/Devices/Keyboard");
	char buf[256];

	while (true)
	{
		GetCurrentDirectory(buf);
		c->Write(buf);
		c->Write(">");
		k->Read(buf);
		if (buf[0] == 'c' && buf[1] == 'd')
		{
			if (ChangeDirectory(buf+3) == FILE_NOT_FOUND)
				c->Write("The specified directory could not be found.\n\n");
		}
		else if (CompareString("clear", buf))
		{
			c->Control(CONSOLE_SET_COLOR, White);
			c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
			c->Control(CONSOLE_CLEAR_SCREEN);
		}
		else if (CompareString("exit", buf))
			GetCurrentProcess()->Terminate();
		else if (buf[0] != 0)
		{
			char buf2[256];
			CopyString(buf2, "/FileSystem/Desktop/");
			int i = 0;
			bool foundArg = false;
			while (buf[i] != 0)
			{
				if (buf[i] == ' ')
				{
					buf[i] = 0;
					ConcatenateString(buf2, buf);
					char** args = new char*[1];
					CopyString(args[0], (buf+i+1));
					foundArg = true;
					Object* p = new Process(buf2, true, args, 1);
				}
				i++;
			}
			if (!foundArg)
			{
				ConcatenateString(buf2, buf);
				Object* p = new Process(buf2, true);
			}
			if (GetError() != OK)
				c->Write("The specified program could not be found.\n\n");
		}
	}
}
