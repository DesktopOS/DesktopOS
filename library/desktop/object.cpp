/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* System call
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Object::Object()
{
}

Object::Object(unsigned handle)
{
	this->handle = handle;
}

Object::Object(const char* name, int flags)
{
	param[0] = OBJECT;
	param[1] = (unsigned)name;
	param[2] = flags;
	SYSCALL(OB_CREATE);
	handle = retval;
}

Object::~Object()
{
	Close();
}

Status Object::Close()
{
	param[0] = handle;
	SYSCALL(OBJECT_CLOSE);
	return (Status)retval;
}

Status Object::Delete()
{
	param[0] = handle;
	SYSCALL(OBJECT_DELETE);
	return (Status)retval;
}

AttributeType Object::GetAttribute(char* name, void* buffer)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	param[2] = (unsigned)buffer;
	SYSCALL(OBJECT_GET_ATTRIBUTE);
	return (AttributeType)retval;
}

unsigned Object::GetAttributeSize(char* name)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	SYSCALL(OBJECT_GET_ATTRIBUTE_SIZE);
	return retval;
}

unsigned Object::GetID()
{
	param[0] = handle;
	SYSCALL(OBJECT_GET_ID);
	return retval;
}

unsigned Object::GetName(char* name)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	SYSCALL(OBJECT_GET_NAME);
	return retval;
}

AttributeType Object::GetNextAttribute(char* name, void* buffer, unsigned size)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	param[2] = (unsigned)buffer;
	param[3] = size;
	SYSCALL(OBJECT_GET_NEXT_ATTRIBUTE);
	return (AttributeType)retval;
}

int Object::GetSize()
{
	param[0] = handle;
	SYSCALL(OBJECT_GET_SIZE);
	return retval;
}

void Object::ResetAttributes()
{
	param[0] = handle;
	SYSCALL(OBJECT_RESET_ATTRIBUTES);
}

fileoffset Object::Seek(fileoffset position, int mode)
{
	param[0] = handle;
	param[1] = position & 0xFFFFFFFF;
	param[2] = position >> 32;
	param[3] = mode;
	SYSCALL(FILE_SEEK);
	return retval;
}

void Object::SetAttribute(char* name, void* buffer, AttributeType type, unsigned size)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	param[2] = (unsigned)buffer;
	param[3] = type;
	param[4] = size;
	SYSCALL(OBJECT_SET_ATTRIBUTE);
}

Status Object::SetName(const char* name)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	SYSCALL(OBJECT_SET_NAME);
	return (Status)retval;
}

bool Object::GetNextChild(ObjectInfo* info)
{
	param[0] = handle;
	param[1] = (unsigned)info;
	SYSCALL(OBJECT_GET_NEXT_CHILD);
	return retval;
}

ObjectType Object::GetType()
{
	return type;
}

fileoffset Object::Write(const char* buffer, fileoffset length, fileoffset start)
{
	fileoffset ret = 0;
	param[0] = handle;
	param[1] = (unsigned)buffer;
	param[2] = length & 0xFFFFFFFF;
	param[3] = length >> 32;
	param[4] = start & 0xFFFFFFFF;
	param[5] = start >> 32;
	param[6] = reinterpret_cast<unsigned>(&ret) & 0xFFFFFFFF;
	param[7] = reinterpret_cast<unsigned>(&ret) >> 32;
	SYSCALL(OBJECT_WRITE);
	return ret;
}

fileoffset Object::Read(char* buffer, fileoffset length, fileoffset start)
{
	fileoffset ret = 0;
	param[0] = handle;
	param[1] = (unsigned)buffer;
	param[2] = length & 0xFFFFFFFF;
	param[3] = length >> 32;
	param[4] = start & 0xFFFFFFFF;
	param[5] = start >> 32;
	param[6] = reinterpret_cast<unsigned>(&ret) & 0xFFFFFFFF;
	param[7] = reinterpret_cast<unsigned>(&ret) >> 32;
	SYSCALL(OBJECT_READ);
	return ret;
}

void Object::Reset()
{
	param[0] = handle;
	SYSCALL(OBJECT_RESET);
}

Status Object::Wait()
{
	param[0] = handle;
	SYSCALL(OBJECT_WAIT);
	return (Status)retval;
}
