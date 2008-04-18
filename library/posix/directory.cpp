/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Directory operations (POSIX library)
* Desktop Core Library
****************************************/

#include <desktop.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
using namespace Desktop;

char *getcwd(char *buf, size_t size)
{
	if (!size)
	{
		errno = EINVAL;
		return 0;
	}
	char* buffer = new char[1024];
	GetCurrentDirectory(buffer);
	if ((strlen(buffer) + 1) > size)
	{
		delete[] buffer;
		errno = ERANGE;
		return 0;
	}

	CopyString(buf, buffer, size);
	delete[] buffer;
	return buf;
}
