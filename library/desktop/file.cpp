/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* File object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned param[8];
extern unsigned retval;

File::File(unsigned handle)
: Object(handle)
{
	type = FILE;
}

unsigned File::GetSize()
{
	param[0] = handle;
	SYSCALL(FILE_GET_SIZE);
	return retval;
}

void File::Read(char* buffer, int start, int length)
{
	param[0] = handle;
	param[1] = (unsigned)buffer;
	param[2] = start;
	param[3] = length;
	SYSCALL(FILE_READ);
}
