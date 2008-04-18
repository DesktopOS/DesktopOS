/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Attach device to another device
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <string.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");	
	if (argc < 3)
	{
		c->Write("Usage: attachdevice attachTo filterDevice [position]\n");
		c->Write("Attachs a device to another device. 'filterDevice' will intercept requests heading to 'attachTo'. You can attach either to the top or bottom of the device.\n\n");
	}
	else
	{
		char buf[256];
		Device* attachTo = (Device*)Open(argv[1]);
		Device* filter = (Device*)Open(argv[2]);
		if (!attachTo)
		{
			c->Write("Could not find device to attach\n\n");
			return 0;
		}
		if (!filter)
		{
			c->Write("Could not find filter device\n\n");
			return 0;
		}
		AttachPosition position = ATTACH_TOP;
		if (argc > 3)
		{
			ToUppercase(argv[3], argv[3]);
			if (!strcmp(argv[3], "BOTTOM"))
				position = ATTACH_BOTTOM;
		}
		Status ret = attachTo->Attach(filter, position);
		if (ret == INCORRECT_TYPE)
			c->Write("The device being attached to and/or the filter device are not devices\n\n");
		else if (ret != STATUS_OK)
			c->Write("Unknown error\n\n");
		else
		{
			filter->GetName(buf);
			c->Write(buf);
			c->Write(" attached to ");
			if (position == ATTACH_TOP)
				c->Write("top of ");
			else
				c->Write("bottom of ");
			attachTo->GetName(buf);
			c->Write(buf);
			c->Write("\n\n");
		}
	}
}
