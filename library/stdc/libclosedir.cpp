#include <dirent.h>

extern "C" int closedir(DIR *dirp)
{
	return -1;
}
