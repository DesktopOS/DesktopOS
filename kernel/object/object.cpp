/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Object
* Desktop Core Component
****************************************/

#include <io.h>
#include <kernel.h>
#include <list>
#include <object.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace std;

extern Queue* psRunQueue[32];
extern unsigned obNextId;

Object::Object(const char* path, int flags)
{
	id = 0;
	if (flags & DONT_OPEN)
		refs = 0;
	else
		refs = 1;

	name[0] = 0;
	query = 0;
	size = -1;
	parent = 0;
	child = 0;
	sibling = 0;
	next = 0;
	prev = 0;
	wait = false;

	if (flags & NOT_PERSISTENT)
		persistent = false;
	else
		persistent = true;

	if (flags & DIRECTORY)
		canHaveChildren = true;
	else
		canHaveChildren = false;

	deleteInProgress = false;

	if (path)
	{
		CopyString(name, path, 1024);
		Status create = Create();
		SetError(create);
		if (create != STATUS_OK)
			delete this;
	}
	else
		SetError(STATUS_OK);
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
	return STATUS_OK;
}

Status Object::Create()
{
	if (!name[0])
		return INVALID_NAME;
	Object* dir;

	if (obNextId == 0 && CompareString(name, "/"))
	{
		CopyString(name, "/", 256);
		id = obNextId++;
		return STATUS_OK;
	}
	else
	{
		char* buf = new char[1024];
		if ((dir = ParsePath(name, buf)))
		{
			if (!dir->canHaveChildren)
			{
				delete[] buf;
				return STATUS_NOT_A_DIRECTORY;
			}
			if (!Search(buf, dir))
			{
				dir->AddChild(this);
				CopyString(name, buf, 1024);
				id = obNextId++;
				delete[] buf;
				return STATUS_OK;
			}
			else
			{
				delete[] buf;
				return DUPLICATE_NAME;
			}
		}
	}
	return STATUS_NOT_FOUND;
}

Status Object::Delete()
{
	if (GetChild())
		return DIRECTORY_NOT_EMPTY;

	deleteInProgress = true;
	return STATUS_OK;
}

Status Object::DoDelete()
{
	/*list<Attribute*>::iterator itr;
	for (itr = attributes.begin(); itr != attributes.end(); ++itr)
	{
		delete *itr;
	}
	delete this;*/
	return STATUS_OK;
}

AttributeType Object::GetAttribute(const char* name, void* buffer, unsigned size)
{
	std::vector<Attribute>::iterator itr = find(attributes.begin(), attributes.end(), name);
	if (itr == attributes.end()) {
		return ATTRIBUTE_NOT_FOUND;
	}

	Attribute& attrib = *itr;
	if (attrib.type == STRING)
		CopyString((char*)buffer, (char*)attrib.data, size);
	else if (attrib.type == INTEGER || attrib.type == BOOLEAN)
	{
		unsigned* num = (unsigned*)buffer;
		*num = (unsigned)attrib.data;
	}
	else
		memcpy(buffer, attrib.data, (size < attrib.size ? size : attrib.size));
	return attrib.type;
}

unsigned Object::GetID()
{
	return id;
}

unsigned Object::GetName(char* name)
{
	CopyString(name, this->name, 256);
	return StringLength(name);
}

int Object::GetSize()
{
	return size;
}

Object::Type Object::GetType()
{
    if (dynamic_cast<Device*>(this))
    {
        return DEVICE;
    }
    else if (dynamic_cast<Driver*>(this))
    {
        return DRIVER;
    }
    else if (dynamic_cast<Event*>(this))
    {
        return EVENT;
    }
    else if (dynamic_cast<Link*>(this))
    {
        return LINK;
    }
    else if (dynamic_cast<Mapping*>(this))
    {
        return MAPPING;
    }
    else if (dynamic_cast<Process*>(this))
    {
        return PROCESS;
    }
    else if (dynamic_cast<Semaphore*>(this))
    {
        return SEMAPHORE;
    }
    else if (dynamic_cast<Thread*>(this))
    {
        return THREAD;
    }
    else if (dynamic_cast<Timer*>(this))
    {
        return TIMER;
    }
    else
    {
        return OBJECT;
    }
}

unsigned Object::GetAttributeSize(char* name)
{
	std::vector<Attribute>::iterator itr = find(attributes.begin(), attributes.end(), name);
	if (itr == attributes.end()) {
		return ATTRIBUTE_NOT_FOUND;
	}

	return itr->size;
}

fileoffset Object::Read(char* buffer, fileoffset length, fileoffset start)
{
	if (query) {
		return (fileoffset)query->Query(this, QUERY_READ, buffer, length, start);
	} else {
		return STATUS_NOT_IMPLEMENTED;
	}
}

void Object::SetAttribute(const char* name, void* buffer, AttributeType type, unsigned size)
{
	std::vector<Attribute>::iterator itr = find(attributes.begin(), attributes.end(), name);
	if (itr == attributes.end()) {
		itr = attributes.insert(attributes.end(), Attribute(name));
	}

	Attribute& attrib = *itr;
	attrib.type = type;
	attrib.size = size;
	if (attrib.type == STRING)
	{
		unsigned length = StringLength((char*)buffer) + 1;
		attrib.data = new char[length];
		CopyString((char*)attrib.data, (char*)buffer, length);
	}
	else if (attrib.type == INTEGER || attrib.type == BOOLEAN)
		attrib.data = buffer;
	else
	{
		attrib.data = malloc(size);
		memcpy(attrib.data, buffer, attrib.size);
	}
}

Status Object::SetName(const char* path)
{
	if (parent && Search(path, (Object*)parent))
		return DUPLICATE_NAME;
	CopyString(name, path, 256);
	return STATUS_OK;
}

fileoffset Object::Query(void* path, QueryType type, void* buffer, fileoffset length, fileoffset start)
{
	return STATUS_NOT_IMPLEMENTED;
}

Status Object::Wait()
{
	//DisabledInterruptsRegion dir;
	if (wait)
	{
		AddThreadWaitForObject(this);
	}
	return STATUS_OK;
}

fileoffset Object::Write(const char* buffer, fileoffset length, fileoffset start)
{
	if (query) {
		return (fileoffset)query->Query(this, QUERY_WRITE, const_cast<char*>(buffer), length, start);
	}
	else {
		return STATUS_NOT_IMPLEMENTED;
	}
}
