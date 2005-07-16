/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* View object information
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/Devices/Console");
	char buf[256];
	char buf2[256];
	GetCurrentProcess()->GetParentProcess()->GetWorkingDirectory(buf);
	ChangeDirectory(buf);	

	GetArguments(buf);
	if (buf[0] == 0)
		c->Write("Usage: info filename\n\n");
	else
	{
		Object* obj = Open(buf, false);
		if (!obj->handle)
		{
			c->Write("File not found");
			GetCurrentProcess()->Terminate();
		}
		c->Write("Information about '");
		obj->GetName(buf2);
		c->Write(buf2);
		c->Write("'\n\nPath:   ");
		GetFullPath(buf, buf2);
		c->Write(buf2);
		c->Write("\n");
		switch (obj->GetType())
		{
		case PROCESS:
			c->Write("Image name:   ");
			((Process*)obj)->GetProcessName(buf);
			c->Write(buf);
			c->Write("\nPriority:   ");
			switch (((Process*)obj)->GetPriority())
			{
			case 0:
			case 1:
				c->Write("Idle");
				break;
			case 2:
			case 3:
				c->Write("Very low");
				break;
			case 4:
			case 5:
				c->Write("Low");
				break;
			case 6:
			case 7:
				c->Write("Low-medium");
				break;
			case 8:
			case 9:
				c->Write("Medium");
				break;
			case 10:
			case 11:
				c->Write("Medium-high");
				break;
			case 12:
			case 13:
				c->Write("High");
			}
			c->Write("\nProcessing time:   ");
			ToString(((Process*)obj)->GetProcessingTime(), buf);
			c->Write(buf);
			c->Write(" milliseconds\n");
			break;
		case THREAD:
			c->Write("Priority:   ");
			switch(((Thread*)obj)->GetPriority())
			{
			case -31:
				c->Write("Idle");
				break;
			case -4:
			case -3:
				c->Write("Low");
				break;
			case -2:
			case -1:
				c->Write("Low-medium");
				break;
			case 0:
			case 1:
				c->Write("Medium");
				break;
			case 2:
			case 3:
				c->Write("Medium-high");
				break;
			case 4:
				c->Write("High");
				break;
			}
			c->Write("\nProcessing time:   ");
			ToString(((Thread*)obj)->GetProcessingTime(), buf);
			c->Write(buf);
			c->Write(" milliseconds\n");
			break;
		case TIMER:
			c->Write("Time remaining:   ");
			ToString(((Timer*)obj)->GetTimeRemaining(), buf);
			c->Write(buf);
			c->Write(" milliseconds\n");
			break;
		}
		int size = obj->GetSize();
		if (size != -1)
		{
			c->Write("Size:   ");
			ToString(size, buf);
			c->Write(buf);
			c->Write(" bytes\n");
		}
		c->Write("\n");
	}
	GetCurrentProcess()->Terminate();
}
