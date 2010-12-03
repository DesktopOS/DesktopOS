#include <unistd.h>

extern "C" int pipe(int fildes[2])
{
	return -1;
}
