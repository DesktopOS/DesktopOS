/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#include "mm.h"
#include "debug.h"
#include <rtl.h>
#include <io.h>
using namespace Kernel::Memory;

PageDirectory::PageDirectory(unsigned long* address)
{
	if (!address)
		KePanic("Null page directory");
	pageDirectory = address;
}

void PageDirectory::Initialize()
{
	for (int i = 0; i < 1024; i++)
		AddPageTable(i, (unsigned long*)0, Supervisor, Both, No);
}

void PageDirectory::AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	pageDirectory[page] = (unsigned long)table;
	pageDirectory[page] = pageDirectory[page] | perm | rw | present;
}

unsigned long* PageDirectory::GetPageTable(unsigned long* address)
{
	int index = (unsigned long)address / 4194304;
	//KePanic(RtlUnsignedIntegerToString(pageDirectory[index] & 0xFFFFF000,16));
	return (unsigned long*)(pageDirectory[index] & 0xFFFFF000);
}

unsigned long* MmGetPageTable(unsigned long* base, unsigned long* address)
{
	int index = (unsigned long)address / 4194304;
	unsigned long* pageDirectory = base;
	//KePanic(RtlUnsignedIntegerToString(pageDirectory[index] & 0xFFFFF000,16));
	return (unsigned long*)(pageDirectory[index] & 0xFFFFF000);
}

unsigned long* PageDirectory::GetAddress()
{
	return pageDirectory;
}

void Kernel::Memory::StartPaging(unsigned long* directory)
{
	//KePanic(RtlUnsignedIntegerToString((unsigned long)directory,16));
	write_cr3(directory);
	write_cr0(read_cr0() | 0x80000000);
}

PageTable::PageTable(unsigned long* address)
{
	pageTable = address;
}

void PageDirectory::SetPageTable(unsigned long* address, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	int p = (unsigned long)address / 4194304;
	KePanic(RtlUnsignedIntegerToString(p,16));
	pageDirectory[p] = (unsigned long)table;
	pageDirectory[p] |= perm | rw | present;
	write_cr3(read_cr3());
}

void PageTable::MapMemory(unsigned long address, unsigned int megabytes)
{
	unsigned int iterations = megabytes * 256;
	for (unsigned int i = 0; i < iterations; i++)
	{
		pageTable[i] = (address | Supervisor | Both | Yes);
		address += 4096;
	}
}

void PageTable::SetEntry(unsigned long* index, unsigned long* address, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	unsigned long idx = (unsigned long)index;
	//address = (unsigned long*)0x800000;
	pageTable[(idx-idx/4194304*idx)/4096] = ((unsigned long)address & 0xFFFFF000 | perm | rw | present);
	return;
}

void MmSetPageTableEntry(unsigned long* base, unsigned long* index, unsigned long* address, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	unsigned long* pageTable = base;
	unsigned long idx = (unsigned long)index;
	//address = (unsigned long*)0x800000;
	pageTable[(idx-idx/4194304*idx)/4096] = ((unsigned long)address & 0xFFFFF000 | perm | rw | present);
}

unsigned long* PageTable::GetAddress()
{
	return pageTable;
}

/*void Kernel::Memory::PageFault()
{
	unsigned long* address = read_cr2();
	PageDirectory pageDir(read_cr3());
	//KePanic(RtlUnsignedIntegerToString((unsigned long)address,16));
	if ()
	{
		PageTable pageTable(MmAllocatePage());
		//pageTable.SetEntry((unsigned long*)address, MmAllocatePage());
		MmSetPageTableEntry(MmAllocatePage(), address, MmAllocatePage(), Supervisor, Both, Yes);
		KePanic("!");
		pageDir.SetPageTable(address, pageTable.GetAddress());
	}
	else
	{
		KePanic("Pagedir != 0");
		PageTable pageTable((unsigned long*)pageDir.GetPageTable(address));
		pageTable.SetEntry((unsigned long*)address, MmAllocatePage());
	}
}*/

void MmPageFault()
{
	/*unsigned long* address = read_cr2();
	unsigned long* base = read_cr3();
	if (1)
	{
		MmSetPageTableEntry(MmAllocatePage(), address, MmAllocatePage(), Supervisor, Both, Yes);
		KePanic("!");
		//pageDir.SetPageTable(address, pageTable.GetAddress());
	}
	else
	{
		KePanic("Pagedir != 0");
		//PageTable pageTable((unsigned long*)pageDir.GetPageTable(address));
		//pageTable.SetEntry((unsigned long*)address, MmAllocatePage());
	}*/
}
