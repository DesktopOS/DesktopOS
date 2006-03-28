/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Display version information
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main()
{
	Version ver;
	GetVersion(&ver);
	char buf[32];

	Object* c = Open("/System/Devices/Console");
	c->Write("Desktop Operating System\n");

	ToString(ver.major, buf);
	c->Write("Version ");
	c->Write(buf);
	c->Write(".");
	ToString(ver.minor, buf);
	c->Write(buf);
	c->Write(".");
	ToString(ver.minor, buf);
	c->Write(buf);

	if (ver.betaStatus < VERSION_BETA_1)
		c->Write(" Alpha");
	else if (ver.betaStatus < VERSION_FINAL)
		c->Write(" Beta");
	c->Write("\n");
	c->Write("Copyright (C)2003-2006 Andrew Harper\n\n");
}
