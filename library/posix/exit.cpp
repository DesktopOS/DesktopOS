/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Exit (POSIX library)
* Desktop Core Library
****************************************/

#include <desktop.h>
#include <unistd.h>
using namespace Desktop;

unsigned sleep(unsigned seconds)
{
	Sleep(seconds * 1000);
	return 0;
}
