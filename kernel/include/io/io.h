/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Basic Input/Output driver
* Desktop Core Component
****************************************/

#ifndef IO_H_131A37A
#define IO_H_131A37A

namespace Kernel
{
	class IO
	{
	public:
		void WritePort(unsigned char port, unsigned char val);
		unsigned char ReadPort(unsigned char port);
		void Wait();
	};
}

#endif
