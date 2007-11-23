#include <kernel.h>
using namespace Kernel;

size_t strnlen(const char *s, size_t maxlen)
{
	size_t i = 0;
	while (s[i] && i < maxlen)
		i++;
	return i;
}
