/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	char c;
	Device* k = (Device*)Open("/System/Devices/Keyboard");
	while ((c = k->Control(KEYBOARD_GET_CHARACTER)))
	{
		printf("%d ", c);
	}
}
