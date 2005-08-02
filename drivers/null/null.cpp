#include <kernel.h>
using namespace Kernel;

extern "C" void InitializeDriver()
{
	Object* c = Ob::Open("/System/Devices/Console");
	c->Write("Null device driver loaded\n\n");
}
