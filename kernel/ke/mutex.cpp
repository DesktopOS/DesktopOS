/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Mutex
* Desktop Core Component
****************************************/

#include <ke.h>
using namespace Kernel;

Mutex::Mutex(char* name)
: Object(name)
{
	wait = true;
}

Status Mutex::Wait()
{
	Object::Create();
	return WAIT_FOR_OBJECT;
}

Status Mutex::Close()
{
	wait = false;
	return OK;
}
