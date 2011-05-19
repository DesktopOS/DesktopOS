#include <debug.h>

void abort()
{
	Kernel::Panic("Execution has been aborted");
	while (true);
}
