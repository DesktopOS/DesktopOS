/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Kernel panic
* Desktop Core Component
****************************************/

#include "io/console.h"
#include "debug/panic.h"
#include "intr/idt.h"
using namespace Kernel;

void Kernel::panic(char* message)
{
	Console* console;
	console = Console::CurrentConsole;
	console->SetDefaultColor(Color::BrightWhite);
	console->SetDefaultBackColor(BackColor::Blue);
	console->ClearScreen(BackColor::Blue);
	console->Write("Kernel Panic: ");
	console->WriteLine(message);
	console->WriteLine("\nThe operating system has been halted to prevent any damage to your data. Please reboot your computer.\n");
	console->WriteLine("\nDesktop Operating System, Version 1.0.0 Pre-alpha");
	console->WriteLine("Copyright (C) 1996-2003 Andrew Harper. All rights reserved.");
	Interrupts::DisableInterrupts();
	asm("hlt");
}
