/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Page table descriptor
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

PTE::PTE(void* virtualAddr, void* physicalAddr)
{
	virtualAddress = virtualAddr;
	physicalAddress = physicalAddr;
}

bool PTE::operator==(const void* rhs)
{
	return physicalAddress == rhs;
}
