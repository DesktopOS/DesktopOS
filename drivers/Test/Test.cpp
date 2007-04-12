/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Kernel-mode test suite
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;


DriverExport Status InitializeDriver(Driver* driver)
{
	void* array[128];
	
	for (int a=0; a < 20; a++)
	{
		//Allocate physical memory
		int n=0;
		for (int i=0x1000; i<0x2000000; i *= 2)
		{
			array[n++] = MmAllocatePhysicalMemory(i);
		}
		
		//Free physical memory
		int i = 0x1000;
		for (int x=0; x< n; x++)
		{
			MmFreePhysicalMemory(array[x], i);
			i *= 2;
		}
	}
	
	return OK;
}
