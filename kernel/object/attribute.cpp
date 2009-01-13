/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Attribute support
* Desktop Core Component
****************************************/

#include <debug.h>
#include <object.h>
#include <runtime.h>
using namespace Kernel;

Attribute::Attribute(const char* name, void* data, AttributeType type, unsigned size)
{
	unsigned length = StringLength(name) + 1;
	this->name = new char[length];
	CopyString(this->name, name, length);
	if (type == STRING)
	{
		length = StringLength((char*)data) + 1;
		this->data = new char[length];
		CopyString((char*)this->data, (char*)data, length);
		this->size = length - 1;
	}
	else if (type == DATA)
	{
		this->data = new char[size];
		memcpy(this->data, data, size);
		this->size = size;
	}
	else
	{
		this->data = data;
		this->size = 0;
	}
	this->type = type;
}

Attribute::Attribute(const char* name)
{
	unsigned length = StringLength(name) + 1;
	this->name = new char[length];
	CopyString(this->name, name, length);
	type = INTEGER;
}

Attribute::Attribute()
{
}

/*Attribute::Attribute(const Attribute& ra)
{
	unsigned length = Runtime::StringLength(ra.name) + 1;
	this->name = new char[length];
	CopyString(this->name, ra.name, length);
	type = ra.type;
	size = ra.size;
	if (type == STRING)
	{
		length = Runtime::StringLength((char*)ra.data) + 1;
		this->data = new char[length];
		CopyString((char*)this->data, (char*)ra.data, length);
	}
	else if (type == DATA)
	{
		this->data = Memory::Allocate(size);
		Memory::Copy(ra.data, this->data, size);
	}
	else
	{
		this->data = data;
	}
}

Attribute::~Attribute()
{
	delete[] name;
	if (type == STRING || type == DATA)
		delete[] (char*)data;
}*/

bool Attribute::operator==(const char* rcp)
{
	DbgPrintf("operator==char* = %d", !strcmp(name, rcp));
	return !strcmp(name, rcp);
}

bool Attribute::operator== (const Attribute& rhs)
{
	DbgPrintf("operator==");
	return !strcmp(name, rhs.name);
}

bool Attribute::operator< (const Attribute& rhs)
{
	DbgPrintf("operator<");
	return strcmp(name, rhs.name) < 0;
}
