/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <io.h>
#include <ob.h>
#include <const.h>
using namespace Kernel;

Device::Device(char* name)
: Object(name)
{
}
