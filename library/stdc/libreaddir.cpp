#include <dirent.h>

extern "C" struct dirent* readdir(DIR *dirp)
{
	return (struct dirent*)0;
}
