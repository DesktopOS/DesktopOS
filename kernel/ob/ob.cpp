/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Object manager
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ob;

Object *obRoot;
unsigned obNextId;
extern Queue* psRunQueue[32];

bool Ob::GetNextChild(unsigned handle, ObjectInfo* info)
{
	ObjectHandle* h;
	LinkedList* handles = Ps::GetCurrentProcess()->handles;
	handles->Reset();
	while (h = (ObjectHandle*)handles->CurrentItem())
	{
		if (h->handle == handle)
		{
			if (h->iterator == 0)
				h->iterator = new TreeIterator(h->object);
			Object* ob = (Object*)h->iterator->GetNextChild();
			if (ob == 0)
				return false;
			Runtime::CopyString(info->name, ob->name);
			info->type = ob->type;
			return true;
		}
		handles->Next();
	}
	return false;
}

void Ob::Initialize()
{
	obNextId = 0;
	obRoot = new Object("");
}

void Ob::Reset(unsigned handle)
{
	ObjectHandle* h;
	LinkedList* handles = Ps::GetCurrentProcess()->handles;
	handles->Reset();
	while (h = (ObjectHandle*)handles->CurrentItem())
	{
		if (h->handle == handle)
		{
			if (h->iterator == 0)
				h->iterator = new TreeIterator(h->object);
			else
				h->iterator->Reset();
			return;
		}
		handles->Next();
	}
	return;
}

Object::Object(char* path)
{
	id = 0;
	refs = 0;
	Runtime::CopyString(name, path);
	type = OBJECT;
	wait = false;
	status = Create();
}

Object* Ob::ParsePath(char* name, char* buffer, bool query)
{
	Object *current, *obj;
	char ch, temp[256];
	int i, t = 0;

	if (name[0] == '/')
	{
		current = obRoot;
		i = 1;
	}
	else
	{
		if (Ps::GetCurrentProcess())
			current = Ps::GetCurrentProcess()->currentDir;
		else
			current = obRoot;
		i = 0;
	}

	while (ch = name[i++])
	{
		if (ch == '/')
		{
			temp[t] = 0;
			if (obj = Search(temp, current))
			{
				current = obj;
				temp[0] = 0;
				t = 0;
			}
			else
			{
				if (query)
				{
					Runtime::CopyString(buffer, temp);
					Runtime::ConcatenateString(buffer, (name+i-1));
					return current;
				}
				return 0;
			}
		}
		else
		{
			temp[t++] = ch;
		}
	}
	temp[t] = 0;

	Runtime::CopyString(buffer, temp);
	return current;
}

Object* Ob::Search(char* name, Object* dir)
{
	Object* obj;
	if (!dir)
	{
		if (Ps::GetCurrentProcess())
			dir = Ps::GetCurrentProcess()->currentDir;
		else
			dir = obRoot;
	}
	TreeIterator d(dir);
	while (obj = (Object*)d.GetNextChild())
	{
		if (Runtime::CompareString(obj->GetName(), name))
			return obj;
	}
	return 0;
}

Object::Object()
{
	id = 0;
	refs = 0;
	name[0] = 0;
	wait = false;
}

Object* Ob::Open(char* path, bool wait)
{
	char buf[256];
	Object *dir, *obj;

	if (dir = ParsePath(path, buf))
	{
		if (obj = Search(buf, dir))
		{
			if (wait)
				obj->Wait();
			return obj;
		}
	}
	if (dir = ParsePath(path, buf, true))
	{
		obj = dir->Query(buf);
		if (wait)
			obj->Wait();
		return obj;
	}
	return 0;
}

Object* Object::Query(char* path)
{
	return 0;
}

Object* Ob::ChangeDirectory(char* path)
{
	char name[256];
	Object *dir, *obj;
	if (Runtime::CompareString(path, "/"))
	{
		Ps::GetCurrentProcess()->currentDir = obRoot;
		return obRoot;
	}
	if (dir = ParsePath(path, name))
	{
		if (obj = Search(name, dir))
		{
			Ps::GetCurrentProcess()->currentDir = obj;
			return obj;
		}
	}
	return 0;
}

char* Object::GetName()
{
	return name;
}

Status Object::Create()
{
	char buf[256];
	Object* dir;

	if (obNextId == 0 && Runtime::CompareString(name, "/"))
	{
		Runtime::CopyString(name, "/");
		id = obNextId++;
		return OK;
	}
	else
	{
		if (dir = ParsePath(name, buf))
		{
			if (!Search(buf, dir))
			{
				dir->AddChild(this);
				Runtime::CopyString(name, buf);
				id = obNextId++;
				return OK;
			}
		}
	}
	return OK;
}

Status Object::Wait()
{
	if (wait)
	{
		Thread* thread = Ps::GetCurrentThread();
		thread->objectWaits->AddItem(this);
		thread->state = Ps::WAIT;
		psRunQueue[thread->priority]->FindAndDequeue(thread);
		Ps::Yield();
	}
	return OK;
}

Status Object::SetName(char* path)
{
	Runtime::CopyString(name, path);
	return OK;
}

unsigned Object::GetID()
{
	return id;
}

Status Ob::Delete(Object* obj)
{
	if (obj->GetChild())
		return DIRECTORY_NOT_EMPTY;
	obj->Delete();
	delete obj;
	return OK;
}

Status Object::Read(char* output)
{
	Runtime::CopyString(output, "");
	return NOT_IMPLEMENTED;
}

Status Object::Write(char* output)
{
	return NOT_IMPLEMENTED;
}

Status Object::Close()
{
	if (refs > 0)
		refs--;
	return OK;
}

Status Ob::Write(unsigned handle, char* text)
{
	Object* o;
	if (o = GetObjectFromHandle(handle))
		return o->Write(text);
	return INVALID_HANDLE;
}

Status Ob::Read(unsigned handle, char* buffer)
{
	Object* o;
	if (o = GetObjectFromHandle(handle))
		return o->Read(buffer);
	return INVALID_HANDLE;
}

unsigned Ob::OpenHandle(char* path, int* type, bool wait)
{
	Object* o = Ob::Open(path, wait);
	if (!o)
		return FILE_NOT_FOUND;
	ObjectHandle* h = new ObjectHandle(o);
	Ps::GetCurrentProcess()->handles->AddItem(h);
	*type = o->type;
	return h->handle;
}

Object* Ob::GetObjectFromHandle(unsigned handle)
{
	ObjectHandle* h;
	LinkedList* handles = Ps::GetCurrentProcess()->handles;
	handles->Reset();
	while (h = (ObjectHandle*)handles->CurrentItem())
	{
		if (h->handle == handle)
			return h->object;
		handles->Next();
	}
	return 0;
}

unsigned Ob::Create(int type, unsigned param1, unsigned param2, unsigned param3)
{
	ObjectHandle* h;
	switch (type)
	{
	case THREAD:
		h = new ObjectHandle(new Thread((void(*)())param1, Ps::GetCurrentProcess(), (Ps::Priority)param2));
		break;
	case TIMER:
		h = new ObjectHandle(new Timer((char*)param1, param2, param3));
	case PROCESS:
		h = new ObjectHandle(new Process((char*)param1, param2));
	default:
		h = new ObjectHandle(new Object((char*)(param1)));
	}
	Ps::GetCurrentProcess()->handles->AddItem(h);
	return h->handle;
}

Object* Ob::GetCurrentDirectory()
{
	return Ps::GetCurrentProcess()->currentDir;
}

unsigned Ob::GetCurrentDirectoryHandle()
{
	ObjectHandle* h = new ObjectHandle(GetCurrentDirectory());
	Ps::GetCurrentProcess()->handles->AddItem(h);
	return h->handle;
}

void Ob::GetNameFromHandle(unsigned handle, char* buffer)
{
	Object* o = GetObjectFromHandle(handle);
	Runtime::CopyString(buffer, o->GetName());
}

Status Object::Delete()
{
	if (refs)
		return OBJECT_IS_OPEN;
	else
		return OK;
}

Status Ob::GetStatus(unsigned handle)
{
	Object* o;
	if (o = GetObjectFromHandle(handle))
	{
		return o->status;
	}
	return INVALID_HANDLE;
}
