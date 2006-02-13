/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <ctype.h>
using namespace Desktop;

int main()
{
	Device* c = (Device*)Open("/System/Devices/Console");
	c->Control(CONSOLE_WRITE_CHARACTER, toupper('a'));
	c->Write("Tester\n");
}
