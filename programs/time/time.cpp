/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Display current time
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main()
{
	Time time;
	GetCurrentTime(&time);
	Object* c = Open("/System/Devices/Console");
	c->Write("It is currently ");
	
	char buf[32];
	ToString(time.month, buf);
	c->Write(buf);
	c->Write("/");
	ToString(time.day, buf);
	c->Write(buf);
	c->Write("/");
	ToString(time.year, buf);
	c->Write(buf);
	c->Write(" ");
	
	if (time.hour)
	{
		ToString((time.hour > 12 ? time.hour - 12 : time.hour), buf);
		c->Write(buf);
	}
	else
		c->Write("12");
	c->Write(":");
	ToString(time.minute, buf, 10, 2);
	c->Write(buf);
	c->Write(":");
	ToString(time.second, buf, 10, 2);
	c->Write(buf);
	if (time.hour >= 12)
		c->Write(" PM\n\n");
	else
		c->Write(" AM\n\n");
}
