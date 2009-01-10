/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Detect CPU type
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

ProcessorType keProcessorType;

void KiDetectCPU()
{
	unsigned eax, ebx, ecx, edx;
	int proc;
	__asm__ __volatile__ ("mov $0, %%eax\n"
						"cpuid\n"
						"mov %%eax, %0\n"
						"mov %%ebx, %1\n"
						"mov %%ecx, %2\n"
						"mov %%edx, %3\n"
						: "=m"(eax), "=m"(ebx), "=m"(ecx), "=m"(edx)
						: :"eax","ebx","ecx","edx");

	if (ebx==0x756e6547 && edx==0x49656e69 && ecx==0x6c65746e)
		proc = 1;
	else if (ebx==0x68747541 && edx==0x69746e65 && ecx==0x444d4163)
		proc = 2;
	else
		proc = 0;

	__asm__ __volatile__ ("mov $1, %%eax\n"
						"cpuid\n"
						"mov %%eax, %0\n"
						"mov %%ebx, %1\n"
						"mov %%ecx, %2\n"
						"mov %%edx, %3\n"
						: "=m"(eax), "=m"(ebx), "=m"(ecx), "=m"(edx)
						: :"eax","ebx","ecx","edx");

	unsigned family = (eax & 0xF00) >> 8;
	unsigned model = (eax & 0xF0) >> 4;
	unsigned ext = (eax & 0xFF00000) >> 20;
	switch (proc)
	{
	case 1:
		if (family == 6)
		{
			if (model < 3)
				keProcessorType = PROCESSOR_INTEL_PENTIUM_PRO;
			else if (model < 7)
				keProcessorType = PROCESSOR_INTEL_PENTIUM_II;
			else
				keProcessorType = PROCESSOR_INTEL_PENTIUM_III;
		}
		else if (family == 15)
		{
			if (ext < 1)
				keProcessorType = PROCESSOR_INTEL_PENTIUM_4;
			else
				keProcessorType = PROCESSOR_INTEL_UNKNOWN_786;
		}
		else
			keProcessorType = PROCESSOR_INTEL_UNKNOWN;
		break;

	case 2:
		if (family == 6)
		{
			if (model < 3)
				keProcessorType = PROCESSOR_AMD_ATHLON;
			else if (model < 4)
				keProcessorType = PROCESSOR_AMD_DURON;
			else if (model < 7)
				keProcessorType = PROCESSOR_AMD_ATHLON;
			else if (model < 8)
				keProcessorType = PROCESSOR_AMD_DURON;
			else
				keProcessorType = PROCESSOR_AMD_ATHLON;
		}
		else if (family == 15)
		{
			if (ext < 1)
			{
				if (model < 5)
					keProcessorType = PROCESSOR_AMD_ATHLON_64;
				else
					keProcessorType = PROCESSOR_AMD_OPTERON;
			}
			else
				keProcessorType = PROCESSOR_AMD_UNKNOWN_786;
		}
		else
			keProcessorType = PROCESSOR_AMD_UNKNOWN;
		break;

	default:
		if (family == 6)
			keProcessorType = PROCESSOR_GENERIC_686;
		else
			keProcessorType = PROCESSOR_GENERIC_UNKNOWN;
	}
}

void Kernel::IdleLoop()
{
	while (true)
	{
		asm("hlt");
	}
}
