/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* File
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

File::File(char* name, unsigned char* buffer, unsigned size)
{
	Runtime::CopyString(this->name, name);
	filebuffer = buffer;
	this->size = size;
}

void File::Read(unsigned char* buffer, bool append)
{
	int i;
	for (i=0; i<size; i++)
		buffer[i] = filebuffer[i];
	if (append)
		buffer[i] = 0;
}

unsigned File::GetSize()
{
	return size;
}
