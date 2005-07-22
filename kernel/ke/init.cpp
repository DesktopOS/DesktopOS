/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System initialization thread
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Kernel::SystemInit()
{
	Object* console = Ob::Open("/Devices/Console");
	Floppy* flp = new Floppy("/Devices/Floppy");
	Fat12* fs = new Fat12("/FileSystem", flp);
	Ob::ChangeDirectory("/FileSystem/Desktop/System");
	console->Write(".");
	Io::AddDriver(&Keyboard::InitializeDriver);
	//new Process("/FileSystem/Desktop/System/Init");
	new Process("/FileSystem/Desktop/test");
	if (Ps::GetError() != OK)
		console->Write("\n\nCould not load 'Init'. System halted.");
}

void Kernel::Breakpoint()
{
}
