/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <graphics.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	char* args[] = {"/Boot Disk/hacker.txt", 0};
	for (int i=0; i<100; i++)
	{
		new Process("/Boot Disk/Desktop/Utilities/view", 0, args, true);
	}
}
