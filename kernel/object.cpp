/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Object
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <dtl.h>
#include <list>
using namespace Kernel;
using namespace std;
using namespace Kernel::Ob;

extern Queue* psRunQueue[32];
extern unsigned obNextId;

Object::Object()
{
	id = 0;
	refs = 1;
	name[0] = 0;
	query = 0;
	size = -1;
	type = OBJECT;
	parent = 0;
	child = 0;
	sibling = 0;
	next = 0;
	prev = 0;
	wait = false;
	persistent = true;
	canHaveChildren = true;
	deleteInProgress = false;
	Ps::SetError(OK);
}

Object::Object(const char* path)
{
	id = 0;
	refs = 1;
	name[0] = 0;
	query = 0;
	size = -1;
	type = OBJECT;
	parent = 0;
	child = 0;
	sibling = 0;
	next = 0;
	prev = 0;
	wait = false;
	persistent = true;
	canHaveChildren = true;
	deleteInProgress = false;

	if (path)
	{
		RtlCopyString(name, path, 1024);
		Status create = Create();
		Ps::SetError(create);
		if (create != OK)
			delete this;
	}
	else
		Ps::SetError(OK);
}

Object::~Object()
{
}

Status Object::Close()
{
	if (refs > 0)
		refs--;
	if (!refs && (deleteInProgress || !persistent))
		return DoDelete();
	return OK;
}

Status Object::Create()
{
	if (!name[0])
		return INVALID_NAME;
	Object* dir;

	if (obNextId == 0 && Runtime::CompareString(name, "/"))
	{
		RtlCopyString(name, "/", 256);
		id = obNextId++;
		return OK;
	}
	else
	{
		char* buf = new char[1024];
		if ((dir = ParsePath(name, buf)))
		{
			if (!dir->canHaveChildren)
			{
				delete[] buf;
				return NOT_A_DIRECTORY;
			}
			if (!Search(buf, dir))
			{
				dir->AddChild(this);
				RtlCopyString(name, buf, 1024);
				id = obNextId++;
				delete[] buf;
				return OK;
			}
			else
			{
				delete[] buf;
				return DUPLICATE_NAME;
			}
		}
	}
	return NOT_FOUND;
}

Status Object::Delete()
{
	if (GetChild())
		return DIRECTORY_NOT_EMPTY;

	deleteInProgress = true;
	return OK;
}

Status Object::DoDelete()
{
	/*list<Attribute*>::iterator itr;
	for (itr = attributes.begin(); itr != attributes.end(); ++itr)
	{
		delete *itr;
	}
	delete this;*/
	return OK;
}

AttributeType Object::GetAttribute(const char* name, void* buffer, unsigned size)
{
	list<Attribute*>::iterator itr = ptrfind(attributes.begin(), attributes.end(), name);
	if (itr == attributes.end())
		return ATTR_NOT_FOUND;
		
	Attribute* attrib = *itr;
	if (attrib->type == STRING)
		RtlCopyString((char*)buffer, (char*)attrib->data, size);
	else if (attrib->type == INTEGER || attrib->type == BOOLEAN)
	{
		unsigned* num = (unsigned*)buffer;
		*num = (unsigned)attrib->data;
	}
	else
		memcpy(buffer, attrib->data, (size < attrib->size ? size : attrib->size));
	return attrib->type;
}

unsigned Object::GetID()
{
	return id;
}

unsigned Object::GetName(char* name)
{
	RtlCopyString(name, this->name, 256);
	return RtlStringLength(name);
}

int Object::GetSize()
{
	return size;
}

unsigned Object::GetAttributeSize(char* name)
{
	list<Attribute*>::iterator itr = ptrfind(attributes.begin(), attributes.end(), name);
	if (itr == attributes.end())
		return ATTR_NOT_FOUND;

	return (*itr)->size;
}

Status Object::Read(char* output, int length, unsigned start)
{
	if (query)
	{
		query->Query(this, QUERY_READ, output, length, start);
		return OK;
	}
	else
		return NOT_IMPLEMENTED;
}

void Object::SetAttribute(const char* name, void* buffer, AttributeType type, unsigned size)
{
	list<Attribute*>::iterator itr = ptrfind(attributes.begin(), attributes.end(), name);
	if (itr == attributes.end())
		attributes.push_back(new Attribute(name, buffer, type, size));
	else
	{
		Attribute* attrib = *itr;
		attrib->type = type;
		attrib->size = size;
		if (attrib->type == STRING)
		{
			unsigned length = RtlStringLength((char*)buffer) + 1;
			attrib->data = new char[length];
			RtlCopyString((char*)attrib->data, (char*)buffer, length);
		}
		else if (attrib->type == INTEGER || attrib->type == BOOLEAN)
			attrib->data = buffer;
		else
		{
			attrib->data = malloc(size);
			memcpy(attrib->data, buffer, attrib->size);
		}
	}
}

Status Object::SetName(const char* path)
{
	if (parent && Search(path, (Object*)parent))
		return DUPLICATE_NAME;
	RtlCopyString(name, path, 256);
	return OK;
}

Object* Object::Query(void* path, QueryType type, char* buffer, int length, unsigned start)
{
	return 0;
}

Status Object::Wait()
{
	IoDisableInterrupts();
	if (wait)
		PsAddThreadWaitForObject(this);
	IoEnableInterrupts();
	return OK;
}

Status Object::Write(const char* output, int start, int length)
{
	if (query)
	{
		query->Query(this, QUERY_WRITE, const_cast<char*>(output), length, start);
		return OK;
	}
	else
		return NOT_IMPLEMENTED;
}
