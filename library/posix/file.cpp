/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Directory operations (POSIX library)
* Desktop Core Library
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <unistd.h>
using namespace Desktop;

ssize_t write(int fildes, const void *buf, size_t nbyte)
{
	fputs((const char*)buf, (FILE*)fildes);
	return nbyte;
}
