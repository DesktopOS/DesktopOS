/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Commandline Shell
* Desktop Core Application
****************************************/

extern "C" int _start()
{
	unsigned short* frameBuffer = (unsigned short*)0xC00B8000;
	*frameBuffer = '%' | 0xF00;
	while (1);
}
