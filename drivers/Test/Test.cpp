/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Kernel-mode test suite
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <io.h>
#include <memory.h>
using namespace Kernel;


DriverExport Status InitializeDriver(Driver* driver)
{
	void* array[128];
	Object* con = Open("/System/Devices/Console");

	con->Write("Physical memory test... ");
	for (int a=0; a < 20; a++)
	{
		//Allocate physical memory
		int n=0;
		for (int i=0x1000; i<0x1000000; i *= 2)
		{
			array[n++] = AllocatePhysicalMemory(i);
			//Debug("alloc", (unsigned)array[--n], i);
		}

		//Free physical memory
		int i = 0x1000;
		for (int x=0; x< n; x++)
		{
			FreePhysicalMemory(array[x], i);
			//Debug("Free", (unsigned)array[x], i);
			i *= 2;
		}
	}
	con->Write("DONE\n");

	con->Write("Virtual memory test... ");
	/*for (int a=0; a < 20; a++)
	{
		//Allocate physical memory
		int n=0;
		for (int i=0x100000; i<0x1000000; i += 0x400000)
		{
			array[n] = AllocateVirtualKernelMemory(i);
			unsigned long* ptr = (unsigned long*)array[n];
			*ptr = i;
			n++;
			//Debug("alloc", (unsigned)array[--n], i);
		}

		//Free physical memory
		int i = 0x100000;
		for (int x=0; x< n; x++)
		{
			FreeVirtualMemory(array[x], i);
			//Debug("Free", (unsigned)array[x], i);
			i += 0x400000;
		}
	}*/
	con->Write("DONE\n");

	con->Write("Malloc test... ");
	for (int a=0; a < 20; a++)
	{
		//Allocate
		int n=0;
		for (int i=0x300000; i>0; i -= 0x32000)
		{
			array[n] = malloc(i);
			n++;
			//Debug("alloc", (unsigned)array[--n], i);
		}

		//Free
		for (int x=0; x< n; x++)
		{
			free(array[x]);
			//Debug("Free", (unsigned)array[x], i);
		}
	}
	con->Write("DONE\n");

	return STATUS_OK;
}
