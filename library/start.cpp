/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Program startup
* Desktop Core Library
****************************************/

#include <desktop.h>
#include <sys/reent.h>
#include <string.h>
using namespace Desktop;

Object* Desktop::input;
Object* Desktop::output;
Object* Desktop::error;

int main(int argc, char* argv[]);

extern "C" int _start()
{
	_REENT_INIT_PTR(_REENT);
	input = new Object((unsigned)0);
	output = new Object(1);
	error = new Object(2);
	char** args = new char*[256];
	int num = GetCurrentProcess()->GetArguments(args);
	main(num, args);
	GetCurrentProcess()->Terminate();
	return 0;
}
