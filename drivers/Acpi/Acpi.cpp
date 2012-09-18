/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include <io.h>
#include <driver.h>
#include "Acpi.h"
using namespace Kernel;

//--- Built-in driver support ---//
#define DriverDefaultClass Acpi
//-------------------------------//

#define THROW_ON_FAILURE(x)	if (x != AE_OK) throw InvalidOperationException();

void Drivers::InitializeDriver(Driver* driver)
{
	THROW_ON_FAILURE(AcpiInitializeSubsystem());
	THROW_ON_FAILURE(AcpiInitializeTables(nullptr, 16, true));
}