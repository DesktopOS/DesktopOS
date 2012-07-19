/******************************************************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* RAII object for disabling interrupts in a region.
* Desktop Core Component
******************************************************************************/

#include <kernel.h>
using namespace Kernel;

int Interrupts::m_disableCount = 1;


DisabledInterruptsRegion::DisabledInterruptsRegion()
{
	Interrupts::Disable();
}

DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
	Interrupts::Enable();
}
