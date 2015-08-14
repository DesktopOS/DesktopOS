/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
*
* Program startup
* Muon Core Library
****************************************/

#include <desktop.h>
#include <sys/reent.h>
#include <string.h>
using namespace Muon;

Object* Muon::input;
Object* Muon::output;
Object* Muon::error;

int main(int argc, char* argv[]);
extern "C" void _init();
extern "C" void _fini();

extern "C" int _start()
{
	_REENT_INIT_PTR(_REENT);
	input = new Object((unsigned)0);
	output = new Object(1);
	error = new Object(2);
	_init();
	char** args = new char*[256];
	int num = GetCurrentProcess()->GetArguments(args);
	int ret = main(num, args);
	_fini();
	exit(ret);
}
