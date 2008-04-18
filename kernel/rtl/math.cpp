/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Math library
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

unsigned Kernel::Runtime::Power(unsigned base, unsigned exp)
{
	unsigned ret = 1;
	for (unsigned i=0; i<exp; i++)
		ret *= base;
	return ret;
}

unsigned Kernel::RtlAlign(unsigned number, unsigned bound)
{
	if (number % bound)
		return number + (bound - (number % bound));
	else
		return number;
}
