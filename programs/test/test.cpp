/****************	************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

void Thread2();
void Thread3();
Mutex* mut;
Object* con;

int main()
{
	mut = new Mutex();
	con = Open("/System/Devices/Console");
	new Thread(&Thread2);
	new Thread(&Thread3);
	for (int i=0; i<7; i++)
	{
		Yield();
		mut->Wait();
		for (int i=0; i<10; i++)
		{
			con->Write("M");
			Sleep(150);
		}
		mut->Release();
		Yield();
	}
}

void Thread2()
{
	for (int i=0; i<3; i++)
	{
		Yield();
		mut->Wait();
		for (int i=0; i<10; i++)
		{
			con->Write(".");
			Sleep(150);
		}
		mut->Release();
		Yield();
	}
}

void Thread3()
{
	while (1)
	{
		Yield();
		mut->Wait();
		for (int i=0; i<10; i++)
		{
			con->Write("$");
			Sleep(150);
		}
		mut->Release();
		Yield();
	}
}
