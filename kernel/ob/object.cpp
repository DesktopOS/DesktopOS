/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ob;

extern Queue* psRunQueue[32];

Object::Object()
{
	attributes = new LinkedList();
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
	deleteInProgress = false;
}

Object::Object(char* path)
{
	attributes = new LinkedList();
	id = 0;
	refs = 1;
	Runtime::CopyString(name, path);
	type = OBJECT;
	query = 0;
	size = -1;
	parent = 0;
	child = 0;
	sibling = 0;
	next = 0;
	prev = 0;
	wait = false;
	deleteInProgress = false;
	Ps::SetError(Create());
}

Object::~Object()
{
	delete attributes;
}

Status Object::Close()
{
	if (refs > 0)
		refs--;
	/*if (refs <= 1 && deleteInProgress)
	{
		Status err = Delete();
		if (err == OK)
			delete this;
	}*/
	return OK;
}

Status Object::Delete()
{
	if (refs > 1)
		return OBJECT_IN_USE;
	else
		return OK;
}

AttributeType Object::GetAttribute(char* name, void* buffer)
{
	Attribute* attrib;
	attributes->Reset();
	
	while (attrib = (Attribute*)(attributes->CurrentItem()))
	{
		if (Runtime::CompareString(name, attrib->name))
		{
			if (attrib->type == STRING)
				Runtime::CopyString((char*)buffer, (char*)attrib->data);
			else if (attrib->type == INTEGER || attrib->type == BOOLEAN)
			{
				unsigned* num = (unsigned*)buffer;
				*num = (unsigned)attrib->data;
			}
			else
				Memory::Copy(attrib->data, buffer, attrib->size);
			return attrib->type;
		}
		attributes->Next();
	}
	return NOT_FOUND;
}

int Object::GetSize()
{
	return size;
}

unsigned Object::GetAttributeSize(char* name)
{
	Attribute* attrib;
	attributes->Reset();
	
	while (attrib = (Attribute*)(attributes->CurrentItem()))
	{
		if (Runtime::CompareString(name, attrib->name))
			return attrib->size;
		attributes->Next();
	}
	return 0;
}

void Object::SetAttribute(char* name, void* buffer, AttributeType type, unsigned size)
{
	Attribute* attrib;
	attributes->Reset();
	
	while (attrib = (Attribute*)(attributes->CurrentItem()))
	{
		if (Runtime::CompareString(name, attrib->name))
		{
			attrib->type = type;
			attrib->size = size;
			if (attrib->type == STRING)
				Runtime::CopyString((char*)attrib->data, (char*)buffer);
			else if (attrib->type == INTEGER || attrib->type == BOOLEAN)
			{
				unsigned* num = (unsigned*)buffer;
				attrib->data = buffer;
			}
			else
				Memory::Copy(buffer, attrib->data, attrib->size);
			return;
		}
		attributes->Next();
	}
	attributes->AddItem(new Attribute(name, buffer, type, size));
}
	

Object* Object::Query(void* path, QueryType type, unsigned char* buffer, int start, int length)
{
	return 0;
}

Status Object::Wait()
{
	if (wait)
	{
		Thread* thread = Ps::GetCurrentThread();
		thread->objectWaits->AddItem(this);
		thread->state = Ps::WAIT;
		psRunQueue[thread->GetAbsolutePriority()]->FindAndDequeue(thread);
		Ps::Yield();
	}
	return OK;
}
