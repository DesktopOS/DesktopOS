/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Program startup
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

//int main();
int main(int argc, char* argv[]);

extern "C" int _start()
{
	Startup(main);
	return 0;
}
