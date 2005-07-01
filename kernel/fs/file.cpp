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
	query = true;
	type = FILE;
}

void File::Read(unsigned char* buffer, int start, int length)
{
	int i,n=0;
	if (length == -1)
		length = size;
	for (i=start; i<(start+length); i++)
		buffer[n++] = filebuffer[i];
}

unsigned File::GetSize()
{
	return size;
}

unsigned Fs::GetSize(unsigned handle)
{
	File* f;
	if ((f = (File*)Ob::GetObjectFromHandle(handle)) && f->type == FILE)
		return f->GetSize();
	return 0;
}

void Fs::Read(unsigned handle, unsigned char* buffer, int start, int length)
{
	File* f;
	if ((f = (File*)Ob::GetObjectFromHandle(handle)) && f->type == FILE)
		f->Read(buffer, start, length);
}
