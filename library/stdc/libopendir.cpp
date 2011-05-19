#include <dirent.h>
#include <errno.h>

extern "C" DIR* opendir(const char *dirname)
{
	return (DIR*)0;
}
