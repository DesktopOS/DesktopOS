/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel panic
* Desktop Core Component
****************************************/

#include "io.h"
#include "debug.h"
#include "intr.h"
using namespace Kernel;

void Kernel::KePanic(char* message)
{
	Console* console;
	console = Console::CurrentConsole;
	console->SetDefaultColor(Color::BrightWhite);
	console->SetDefaultBackColor(BackColor::Blue);
	console->ClearScreen(BackColor::Blue);
	
	console->Write("Kernel Panic: ");
	console->WriteLine(message);
	//KeDisplayRegisterDump();	
	console->WriteLine("\n\nStack backtrace:");
	//KeDisplayStackTrace();
	
	console->WriteLine("\n\nThe operating system has been halted to prevent any damage to your data. Please reboot your computer.\n");
	console->WriteLine("\nDesktop Operating System, Version 1.0.0 Alpha");
	console->WriteLine("Copyright (C) 2003-2005 Andrew Harper. All rights reserved.");
	IoDisableInterrupts();
	KeIdleLoop();
}
