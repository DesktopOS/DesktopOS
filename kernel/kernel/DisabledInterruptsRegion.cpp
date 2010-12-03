/******************************************************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* RAII object for disabling interrupts in a region.
* Desktop Core Component
******************************************************************************/

#include <kernel.h>
using namespace Kernel;

DisabledInterruptsRegion::DisabledInterruptsRegion()
{
	DisableInterrupts();
}

DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
	EnableInterrupts();
}
