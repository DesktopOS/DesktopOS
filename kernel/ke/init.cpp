/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System initialization thread
* Desktop Core Component
****************************************/

#include <ke.h>
#include <io.h>
using namespace Kernel;

void Kernel::SystemInit()
{
	Console::CurrentConsole->WriteLine(" done!\n\nLoading complete. Press any key to reboot.");
	while (true);
}
