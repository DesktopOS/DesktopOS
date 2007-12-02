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
#include <graphics.h>
#include <string.h>
using namespace Desktop;

void func(fileoffset test);

int main(int argc, char* argv[])
{
	Object* file = Open("/Boot Disk/changed.txt");
	file->Write(argv[1], strlen(argv[1]));
}
