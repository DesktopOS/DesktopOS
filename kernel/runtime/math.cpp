/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Math library
* Desktop Core Component
****************************************/

#include <runtime.h>
using namespace Kernel;

unsigned Kernel::Power(unsigned base, unsigned exp)
{
	unsigned ret = 1;
	for (unsigned i=0; i<exp; i++)
		ret *= base;
	return ret;
}

unsigned Kernel::Align(unsigned number, unsigned bound)
{
	if (number % bound)
		return number + (bound - (number % bound));
	else
		return number;
}
