/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Driver object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Driver::Driver(unsigned handle)
: Object(handle)
{
	type = DRIVER;
}

Driver::Driver(const Driver& rhs)
: Object(rhs)
{
}

Driver Desktop::CreateDriver(const std::string& name, int flags)
{
	unsigned handle;
	param[0] = reinterpret_cast<unsigned>(name.c_str());
	param[1] = flags;
	param[2] = reinterpret_cast<unsigned>(&handle);
	SYSCALL(CREATE_DRIVER);
	return Driver(handle);
}
