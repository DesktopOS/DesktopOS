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
	this->name = new char[Runtime::StringLength(name)+1];
	Runtime::CopyString(this->name, name);
	if (type == STRING)
	{
		this->data = new char[Runtime::StringLength((char*)data)+1];
		Runtime::CopyString((char*)this->data, (char*)data);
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
