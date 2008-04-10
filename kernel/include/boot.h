/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Kernel boot loader
* Desktop Core Component
****************************************/

#ifndef BOOT_H_131A37A
#define BOOT_H_131A37A

struct MultibootModule
{
	unsigned start;
	unsigned end;
	char* name;
	unsigned reserved;
};

namespace Kernel
{
	struct Multiboot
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
	};
	
	extern "C" void startup(Multiboot* info);
}

#endif
