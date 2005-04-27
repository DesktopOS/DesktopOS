/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Process start routine
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

int _start()
{
	main();
	GetCurrentThread()->Terminate();
}
