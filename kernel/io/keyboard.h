/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Keyboard driver
* Desktop Core Component
****************************************/

#ifndef KEYBOARD_H_131A37B
#define KEYBOARD_H_131A37B

namespace Kernel
{
	class Keyboard
	{
	public:
		unsigned char GetKey();
	};
}

#endif
