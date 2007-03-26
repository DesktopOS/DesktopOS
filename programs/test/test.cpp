/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	Mapping* map = (Mapping*)Open("/System/Mappings/TestMap");
	void* region = map->Map();
	for (int i=0; i<10; i++)
	{
		Sleep (1000);
		puts((char*)region);
	}
}
