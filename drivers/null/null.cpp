#include <kernel.h>
using namespace Kernel;

extern "C" void InitializeDriver(Driver* driver)
{
	Panic("NULLNULL");
	new Device2("/System/Devices/Null", driver);
}

extern "C" Status Read(Object* device, unsigned char* buffer, int start, int length)
{
	device->GetName((char*)buffer);
	return OK;
}
