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
	Mapping* map = new Mapping("/System/Mappings/TestMap");
	void* region = map->Map();
	for (int i=0; i<10; i++)
	{
		ToString(i, (char*)region);
		Sleep(1000);
	}
}
