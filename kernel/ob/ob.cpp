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
extern bool psHasFirstTaskRun;


/**
 * Returns full path, given a relative path.
 *
 * Parameters
 * --------------------
 *  - name:	Relative or absolute path name.
 *  - path: Absolute path returned by the function.
 */
 
void Ob::GetFullPath(char* name, char* path)
{
	if (name[0] == '/')
		Runtime::CopyString(path, name);
	else
	{
		GetCurrentDirectory(path);
		Runtime::ConcatenateString(path, "/");
		Runtime::ConcatenateString(path, name);
	}
}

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


/**
 * Initializes the object manager subsystem. This function is meant for
 * internal use only.
 */

void Ob::Initialize()
{
	obNextId = 0;
	obRoot = new Object("");
}

/**
 * Resets an object child tree iterator to the beginning.
 *
 * Parameters
 * --------------------
 *  - handle: Handle of the parent object
 */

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

Object* Ob::ParsePath(char* name, char* buffer, bool query)
{
	Object *current, *obj;
	char ch;
	char* temp = new char[256];
	int i, t = 0;

	if (name[0] == '/')
	{
		current = obRoot;
		i = 1;
	}
	else
	{
		if (Ps::GetCurrentProcess())
			current = Open(Ps::GetCurrentProcess()->currentDir, false);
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
					//delete temp;
					return current;
				}
				//delete temp;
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
	//delete temp;
	return current;
}

Object* Ob::Search(char* name, Object* dir)
{
	Object* obj;
	if (!dir)
	{
		if (Ps::GetCurrentProcess())
			dir = Open(Ps::GetCurrentProcess()->currentDir, false);
		else
			dir = obRoot;
	}
	TreeIterator* d = new TreeIterator(dir);
	while (obj = (Object*)d->GetNextChild())
	{
		if (Runtime::CompareString(obj->name, name))
			return obj;
	}
	return 0;
}

Object* Ob::Open(char* path, bool wait)
{
	char* buf = new char[256];
	Object *dir, *obj;

	if (path[0] == '/' && path[1] == 0)
	{
		//delete buf;
		return obRoot;
	}
	if (path[0] != '/' && psHasFirstTaskRun)
	{
		Runtime::CopyString(buf, path);
		Runtime::CopyString(path, Ps::GetCurrentProcess()->currentDir);
		Runtime::ConcatenateString(path, "/");
		Runtime::ConcatenateString(path, buf);
	}
	if (dir = ParsePath(path, buf))
	{
		if (obj = Search(buf, dir))
		{
			if (wait)
				obj->Wait();
			//delete buf;
			return obj;
		}
	}
	if (dir = ParsePath(path, buf, true))
	{
		obj = dir->Query(buf);
		if (obj && wait)
			obj->Wait();
		//delete buf;
		return obj;
	}
	//delete buf;
	return 0;
}

Object* Ob::ChangeDirectory(char* path)
{
	char name[256];
	Object *dir, *obj;
	if (Runtime::CompareString(path, "/"))
	{
		Runtime::CopyString(Ps::GetCurrentProcess()->currentDir, "/");
		return obRoot;
	}
	if (dir = ParsePath(path, name))
	{
		if (obj = Search(name, dir))
		{
			if (path[0] == '/')
				Runtime::CopyString(Ps::GetCurrentProcess()->currentDir, path);
			else
			{
				obj->GetName(name);
				if (Ps::GetCurrentProcess()->currentDir[1] != 0)
					Runtime::ConcatenateString(Ps::GetCurrentProcess()->currentDir, "/");
				Runtime::ConcatenateString(Ps::GetCurrentProcess()->currentDir, name);
			}
			return obj;
		}
	}
	return 0;
}

void Object::GetName(char* name)
{
	Runtime::CopyString(name, this->name);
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

Status Object::SetName(char* path)
{
	Runtime::CopyString(name, path);
	return OK;
}

unsigned Object::GetID()
{
	return id;
}

Status Ob::Delete(char* name)
{
	Object* obj = Open(name, false);
	if (!obj)
		return FILE_NOT_FOUND;
	if (obj->GetChild())
		return DIRECTORY_NOT_EMPTY;
	Status err = obj->Delete();
	if (err == OK)
		delete obj;
	return err;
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

void Ob::Close(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (o)
		o->Close();
}

unsigned Ob::Create(int type, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	ObjectHandle* h;
	switch (type)
	{
	case THREAD:
		{
			Process* parent = Ps::GetCurrentProcess();
			if (param2)
			{
				Process* p;
				if ((p = (Process*)Ob::GetObjectFromHandle(param2)) && p->type == PROCESS)
					parent = p;
			}
			h = new ObjectHandle(new Thread((void(*)())param1, parent, param3, (Ps::ThreadPriority)param4));
			break;
		}
	case TIMER:
		h = new ObjectHandle(new Timer((char*)param1, param2, param3));
		break;
	case PROCESS:
		h = new ObjectHandle(new Process((char*)param1, (char*)param2, param3, (Ps::Priority)param4));
		break;
	default:
		h = new ObjectHandle(new Object((char*)(param1)));
	}
	Ps::GetCurrentProcess()->handles->AddItem(h);
	return h->handle;
}

void Ob::GetCurrentDirectory(char* path)
{
	Ps::GetCurrentProcess()->GetWorkingDirectory(path);
}

void Ob::GetNameFromHandle(unsigned handle, char* buffer)
{
	Object* o = GetObjectFromHandle(handle);
	o->GetName(buffer);
}

Status Object::Delete()
{
	if (refs > 1)
		return OBJECT_IN_USE;
	else
		return OK;
}
