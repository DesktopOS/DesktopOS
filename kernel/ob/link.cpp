/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Object link
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ob;

Link::Link(char* name, char* path)
: Object(name)
{
	type = LINK;
	//Runtime::CopyString(link, path);
}
