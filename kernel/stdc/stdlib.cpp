#include <debug.h>

void abort()
{
	Kernel::Panic("An unhandled and unexpected exception has occurred.");
	while (true);
}
