/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Kernel boot loader
* Desktop Core Component
****************************************/

#ifndef BOOT_H_131A37A
#define BOOT_H_131A37A

namespace Kernel
{
	typedef struct
	{
		unsigned flags;
		unsigned mem_lower;
		unsigned mem_upper;
		unsigned boot_device;
		char* cmdline;
		unsigned mods_count;
		unsigned mods_addr;
		unsigned long long syms1;
		unsigned long long syms2;
		unsigned mmap_length;
		unsigned map_addr;
	} Multiboot;
	
	int main();
}

#endif
