/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* System information
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

extern int mmPhysicalMemory;
extern ProcessorType keProcessorType;

void Kernel::KeGetSystemInformation(SystemInfo* info)
{
	info->architecture = ARCHITECTURE_INTEL_I386;
	info->processor = keProcessorType;
	info->totalMemory = mmPhysicalMemory;
}

unsigned Kernel::KeGetVersion(Version* version)
{
	if (version)
	{
		version->major = 1;
		version->minor = 0;
		version->subminor = 0;
		version->betaStatus = VERSION_ALPHA_1;
	}
	return 0x100;
}
