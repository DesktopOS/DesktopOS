/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Commandline Shell
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main()
{
	Device* c = (Device*)Open("/System/Devices/Console");
	Object* k = Open("/System/Devices/Keyboard");
	char* buf = new char[256];
	char* buf2 = new char[1024];
	bool quote, escape, wait;
	int i, x, y;
	char** args = new char*[256];

	while (true)
	{
		GetCurrentDirectory(buf);
		c->Write(buf);
		c->Write(">");
		if (!k)
			Debug("NO KEYB");
		k->Read(buf, 256);
		while (1);
		if (buf[0] == 'c' && buf[1] == 'd' && buf[2] == ' ')
		{
			Status err = ChangeDirectory(buf+3);
			if (err == NOT_FOUND)
				c->Write("The specified directory could not be found.\n\n");
			if (err == NOT_A_DIRECTORY)
				c->Write("Not a directory\n\n");
		}
		else if (CompareString("clear", buf))
		{
			c->Control(CONSOLE_SET_COLOR, White);
			c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
			c->Control(CONSOLE_CLEAR_SCREEN);
		}
		else if (CompareString("exit", buf))
			return 0;
		else if (buf[0] != 0)
		{
			quote = false;
			escape = false;
			wait = true;
			CopyString(buf2, "/Floppy Disk/Desktop/Utilities/", 1024);
			i = 0, x = 0, y = 0;
			if (buf[StringLength(buf)-1] == '&')
				wait = false;
			char* arg1 = new char[256];
			while (buf[i])
			{
				if (escape)
				{
					arg1[y++] = buf[i];
					escape = false;
				}
				else
				{
					if (buf[i] == ' ')
					{
						if (!quote)
						{
							arg1[y] = 0;
							args[x] = arg1;
							x++;
							y = 0;
							arg1 = new char[256];
						}
						else
							arg1[y++] = buf[i];
					}
					else if (buf[i] == '"')
					{
						if (quote)
						{
							quote = false;
						}
						else
						{
							quote = true;
						}
					}
					else if (buf[i] == '\\')
					{
						escape = true;
					}
					else
						arg1[y++] = buf[i];
				}
				i++;
			}
			arg1[y] = 0;
			args[x++] = arg1;
			args[x] = 0;

			ConcatenateString(buf2, args[0], 1024);
			Object* p;
			if (!args[1])
				p = new Process(buf2, 0, wait);
			else
			{
				for (int y=0; y<x; y++)
					args[y] = args[y+1];
				p = new Process(buf2, args, wait);
			}
			
			if (GetError() != OK)
				c->Write("The specified program could not be found.\n\n");
			p->Close();
			delete[] arg1;
		}
	}

	delete[] buf;
	delete[] buf2;
}
