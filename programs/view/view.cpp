/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* View file contents
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");
	
	if (argc < 2)
	{
		c->Write("Usage: view filename\n");
		c->Write("Displays the contents of one or more files, specified by 'filename'.\n\n");
	}
	else
	{
		for (int i=1; i<argc; i++)
		{
			Object* file = Open(argv[i]);
			if (!file)
				c->Write("File not found\n\n");
			else
			{
				char* buffer = 0;
				int size = 0;
				if (file->GetSize() == -1)
				{
					size = 512;
					buffer = new char[513];
					buffer[512] = 0;
				}
				else if (file->GetSize() == 0)
				{
					GetCurrentProcess()->Terminate();
				}
				else
				{
					size = file->GetSize();
					buffer = new char[file->GetSize()+1];
					buffer[file->GetSize()] = 0;
				}
				if (file->Read(buffer, size) != STATUS_OK)
					c->Write("Only files may be viewed\n\n");
				else
				{
					c->Write(buffer);
					c->Write("\n");
				}
				file->Close();
			}
		}
	}
}
