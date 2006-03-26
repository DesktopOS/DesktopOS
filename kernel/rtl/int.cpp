/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Integer conversions
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

unsigned Kernel::RtlBCDtoInteger(unsigned bcd)
{
	unsigned ret = 0;
	ret += (bcd & 0xF);
	ret += (((bcd & 0xF0) >> 4) * 10);
	ret += (((bcd & 0xF0) >> 8) * 100);
	ret += (((bcd & 0xF0) >> 12) * 1000);
	ret += (((bcd & 0xF0) >> 16) * 10000);
	ret += (((bcd & 0xF0) >> 20) * 100000);
	ret += (((bcd & 0xF0) >> 24) * 1000000);
	ret += (((bcd & 0xF0) >> 28) * 10000000);
	return ret;
}
