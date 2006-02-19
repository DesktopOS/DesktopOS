/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Attribute support
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ob;

Attribute::Attribute(char* name, void* data, AttributeType type, unsigned size)
{
	unsigned length = Runtime::StringLength(name) + 1;
	this->name = new char[length];
	RtlCopyString(this->name, name, length);
	if (type == STRING)
	{
		length = Runtime::StringLength((char*)data) + 1;
		this->data = new char[length];
		RtlCopyString((char*)this->data, (char*)data, length);
	}
	else if (type == DATA)
	{
		this->data = Memory::Allocate(size);
		Memory::Copy(data, this->data, size);
	}
	else
	{
		this->data = data;
	}
	this->type = type;
}

Attribute::~Attribute()
{
	delete name;
	if (type == STRING || type == DATA)
		delete (unsigned*)data;
}

bool Attribute::operator==(const char*& ra)
{
	return Runtime::CompareString(name, ra);
}
