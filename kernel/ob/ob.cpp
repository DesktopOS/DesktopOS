/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Object manager
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <algorithm>
#include <dtl.h>
#include <list>
using namespace Kernel;
using namespace std;
using namespace Kernel::Ob;

Object *obRoot;
unsigned obNextId;
extern Queue* psRunQueue[32];
extern bool psHasFirstTaskRun;


Status Kernel::ObMount(Device* device, const char* directory, const char* filesystem)
{
	char* buf = new char[1024];
	RtlCopyString(buf, "/System/Drivers/", 1024);
	RtlConcatenateString(buf, filesystem, 1024);
	Driver* fs = (Driver*)Ob::Open(buf);
	delete[] buf;
	if (!fs)
		return FILE_NOT_FOUND;
	if (fs->mount)
		return fs->mount(fs, device, directory);
	else
		return NOT_A_FILESYSTEM;
}

Status Kernel::ObMountByHandle(unsigned deviceHandle, const char* directory, const char* filesystem)
{
	Device* device = (Device*)GetObjectFromHandle(deviceHandle);
	if (!device || device->type != DEVICE)
		return FILE_NOT_FOUND;
	return ObMount(device, directory, filesystem);
}

/**
 * Returns full path, given a relative path.
 *
 * Parameters
 * --------------------
 *  - name:	Relative or absolute path name.
 *  - path: Absolute path returned by the function.
 */
 
bool Kernel::ObGetFullPath(char* fullPath, const char* relativePath)
{
	if (relativePath[0] != '/' && psHasFirstTaskRun)
	{
		RtlCopyString(fullPath, Ps::GetCurrentProcess()->currentDir, 1024);
		if (fullPath[0] != '/' || fullPath[1] != 0)
			RtlConcatenateString(fullPath, "/", 1024);
		RtlConcatenateString(fullPath, relativePath, 1024);
	}
	else
		RtlCopyString(fullPath, relativePath, 1024);

	int last = -1;
	for (int i=0; fullPath[i]; i++)
	{
		if (fullPath[i] == '/')
		{
			if (RtlStringLength(fullPath) >= i + 3 && fullPath[i+1] == '.' && fullPath[i+2] == '.' && (fullPath[i+3] == '/' || !fullPath[i+3]))
			{
				if (last < 0)
					return false;
				RtlCopyString(fullPath + last, fullPath + i + 3, 1024);
				i = last - 1;
				last = -1;
				for (int x = i - 1; x >= 0; x--)
				{
					if (fullPath[x] == '/')
					{
						last = x;
						break;
					}
				}
			}
			else if (fullPath[i+1] == '.' && (fullPath[i+2] == '/' || !fullPath[i+2]))
			{
				RtlCopyString(fullPath + i, fullPath + i + 2, 1024);
				i--;
			}
			else
				last = i;
		}
	}

	if (!fullPath[0])
	{
		fullPath[0] = '/';
		fullPath[1] = 0;
	}
	return true;
}

bool Ob::GetNextChild(unsigned handle, ObjectInfo* info)
{
	list<ObjectHandle*>::iterator itr = ptrfind(Ps::GetCurrentProcess()->handles.begin(), Ps::GetCurrentProcess()->handles.end(), handle);
	if (itr == Ps::GetCurrentProcess()->handles.end())
		return false;
	
	if ((*itr)->iterator == 0)
		(*itr)->iterator = new ObjectIterator((*itr)->object);
	Object* ob = (*itr)->iterator->GetNextChild();
	if (ob == 0)
		return false;
	RtlCopyString(info->name, ob->name, 256);
	info->type = ob->type;
	info->size = ob->size;
	info->isDirectory = ob->canHaveChildren;
	return true;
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
	list<ObjectHandle*>::iterator itr = ptrfind(Ps::GetCurrentProcess()->handles.begin(), Ps::GetCurrentProcess()->handles.end(), handle);
	if (itr == Ps::GetCurrentProcess()->handles.end())
		return;

	if ((*itr)->iterator == 0)
		(*itr)->iterator = new ObjectIterator((*itr)->object);
	else
		(*itr)->iterator->Reset();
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

	while ((ch = name[i++]))
	{
		if (ch == '/')
		{
			temp[t] = 0;
			if ((obj = Search(temp, current)))
			{
				current = obj;
				temp[0] = 0;
				t = 0;
			}
			else
			{
				if (query)
				{
					RtlCopyString(buffer, temp, 1024);
					RtlConcatenateString(buffer, (name+i-1), 1024);
					delete temp;
					return current;
				}
				delete temp;
				return 0;
			}
		}
		else
		{
			temp[t++] = ch;
		}
	}
	temp[t] = 0;

	RtlCopyString(buffer, temp, 1024);
	delete temp;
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
	while ((obj = (Object*)d->GetNextChild()))
	{
		if (Runtime::CompareString(obj->name, name))
		{
			delete d;
			return obj;
		}
	}
	delete d;
	return 0;
}

Object* Ob::Open(const char* pth, bool wait)
{
	if (pth[0] == '/' && !pth[1])
		return obRoot;

	char* buf = new char[1024];
	char* path = new char[1024];
	Object *dir, *obj;

	if (!ObGetFullPath(path, pth))
	{
		delete[] buf;
		delete[] path;
		return 0;
	}
	
	if ((dir = ParsePath(path, buf)))
	{
		if ((obj = Search(buf, dir)))
		{
			//if (obj->deleteInProgress)
			//	return 0;
			obj->refs++;
			if (wait)
				obj->Wait();
			delete buf;
			delete path;
			/*if (obj->type == LINK)
				return Open(((Link*)obj)->link);*/
			return obj;
		}
	}
	if ((dir = ParsePath(path, buf, true)))
	{
		if ((obj = dir->Query(buf)))
			obj->refs++;
		//if (obj->deleteInProgress)
		//	return 0;
		if (obj && wait)
			obj->Wait();
		delete buf;
		delete path;
		/*if (obj->type == LINK)
			return Open(((Link*)obj)->link);*/
		return obj;
	}
	delete buf;
	delete path;
	return 0;


	/*Object *current, *obj;
	char ch;
	char* temp = new char[262];
	char* buffer = new char[262];
	char* name = new char[262];
	buffer[0] = 0;
	int i = 0, t = 0;

	Runtime::CopyString(name, path);
	if (path[0] == '/' && path[1] == 0)
	{
		delete temp;
		delete buffer;
		delete name;
		return obRoot;
	}
	if (path[0] != '/' && psHasFirstTaskRun)
	{
		Runtime::CopyString(name, Ps::GetCurrentProcess()->currentDir);
		if (path[0] != '/' || path[1] != 0)
			Runtime::ConcatenateString(name, "/");
		Runtime::ConcatenateString(name, path);
	}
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
			if (!current->query)
			{
				if (obj = Search(temp, current))
				{
					current = obj;
					temp[0] = 0;
					t = 0;
				}
				else
				{
					delete temp;
					delete buffer;
					delete name;
					return 0;
				}
			}
			else
			{
				Runtime::CopyString(buffer, temp);
				Runtime::ConcatenateString(buffer, (name+i-1));
				break;
			}
		}
		else
		{
			temp[t++] = ch;
		}
	}
	temp[t] = 0;
	if (current->query && !buffer[0])
	{
		Runtime::CopyString(buffer, temp);
		Runtime::ConcatenateString(buffer, (name+i-1));
	}

	if (current->query)
	{
		obj = current->Query(buffer);
		if (obj && wait)
			obj->Wait();
		delete temp;
		delete buffer;
		delete name;
		return obj;
	}
	else
	{
		if (obj = Search(temp, current))
		{
			if (wait)
				obj->Wait();
			delete temp;
			delete buffer;
			delete name;
			return obj;
		}
	}
	
	delete temp;
	delete buffer;
	delete name;
	return 0;*/
}

Object* Ob::ChangeDirectory(char* path)
{
	Object* obj = Open(path, false);
	if (obj)
	{
		if (!obj->canHaveChildren)
		{
			Ps::SetError(NOT_A_DIRECTORY);
			return 0;
		}
		Ps::SetError(OK);
		ObGetFullPath(Ps::GetCurrentProcess()->currentDir, path);
		return obj;
	}
	else
	{
		Ps::SetError(FILE_NOT_FOUND);
		return 0;
	}
}

void Object::GetName(char* name)
{
	RtlCopyString(name, this->name, 256);
}

Status Object::SetName(char* path)
{
	RtlCopyString(name, path, 256);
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
	/*if (obj->deleteInProgress)
		return OK;
	if (obj->refs >= 1)
	{
		obj->deleteInProgress = true;
		return OK;
	}*/
	Status err = obj->Delete();
	if (err == OK)
		delete obj;
	return err;
}

Status Object::Read(unsigned char* output, int start, int length)
{
	if (query)
	{
		query->Query(this, QUERY_READ, output, start, length);
		return OK;
	}
	return NOT_IMPLEMENTED;
}

Status Object::Write(const char* output, int start, int length)
{
	return NOT_IMPLEMENTED;
}

AttributeType Ob::GetAttribute(unsigned handle, char* name, void* buffer, unsigned size)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->GetAttribute(name, buffer, size);
	return NOT_FOUND;
}

unsigned Ob::GetAttributeSize(unsigned handle, char* name)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->GetAttributeSize(name);
	return 0;
}

void Ob::SetAttribute(unsigned handle, char* name, void* buffer, AttributeType type, unsigned size)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		o->SetAttribute(name, buffer, type, size);
}

Status Ob::Write(unsigned handle, char* text)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->Write(text);
	return INVALID_HANDLE;
}

Status Ob::Read(unsigned handle, unsigned char* buffer, int start, int length)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->Read(buffer, start, length);
	return INVALID_HANDLE;
}

int Ob::GetSize(unsigned handle)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->GetSize();
	return -2;
}

unsigned Ob::OpenHandle(char* path, int* type, bool wait)
{
	Object* o = Ob::Open(path, wait);
	if (!o)
		return 0;
	ObjectHandle* h = new ObjectHandle(o);
	Ps::GetCurrentProcess()->handles.push_front(h);
	*type = o->type;
	return h->handle;
}

Object* Ob::GetObjectFromHandle(unsigned handle)
{
	list<ObjectHandle*>::iterator itr = ptrfind(Ps::GetCurrentProcess()->handles.begin(), Ps::GetCurrentProcess()->handles.end(), handle);
	if (itr == Ps::GetCurrentProcess()->handles.end())
		return 0;

	return (*itr)->object;
}

void Ob::Close(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (o)
		o->Close();
}

unsigned Ob::Create(int type, unsigned param1, unsigned param2, unsigned param3, unsigned param4, unsigned param5)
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
			h = new ObjectHandle(new Thread((void(*)())param1, parent, param3, (Ps::ThreadPriority)param4, (void(*)())param5));
			break;
		}
	case TIMER:
		h = new ObjectHandle(new Timer((char*)param1, param2, param3));
		break;
	case PROCESS:
		h = new ObjectHandle(new Process((char*)param1, (char**)param2, param3, (Ps::Priority)param4));
		break;
	case DRIVER:
		h = new ObjectHandle(new Driver((char*)param1, 0, 0));
		break;
	case EVENT:
		h = new ObjectHandle(new Event((char*)param1, param2, param3));
		break;
	default:
		h = new ObjectHandle(new Object((char*)(param1)));
	}
	Ps::GetCurrentProcess()->handles.push_front(h);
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

AttributeType Ob::GetNextAttribute(unsigned handle, char* name, void* buffer, unsigned size)
{
	list<ObjectHandle*>::iterator hnd = ptrfind(Ps::GetCurrentProcess()->handles.begin(), Ps::GetCurrentProcess()->handles.end(), handle);
	if (hnd == Ps::GetCurrentProcess()->handles.end())
		return NOT_FOUND;

	if ((*hnd)->aIterator == (*hnd)->object->attributes.end())
		return NOT_FOUND;

	Attribute* attrib = *((*hnd)->aIterator);
	if (attrib->type == STRING)
		RtlCopyString((char*)buffer, (char*)attrib->data, size);
	else if (attrib->type == INTEGER || attrib->type == BOOLEAN)
	{
		unsigned* num = (unsigned*)buffer;
		*num = (unsigned)attrib->data;
	}
	else
		Memory::Copy(attrib->data, buffer, (size < attrib->size ? size : attrib->size));
	RtlCopyString(name, attrib->name, 256);
	++((*hnd)->aIterator);
	return attrib->type;
}

void Ob::ResetAttributes(unsigned handle)
{
	list<ObjectHandle*>::iterator hnd = ptrfind(Ps::GetCurrentProcess()->handles.begin(), Ps::GetCurrentProcess()->handles.end(), handle);
	if (hnd == Ps::GetCurrentProcess()->handles.end())
		return;

	(*hnd)->aIterator = (*hnd)->object->attributes.begin();
}

Status Ob::Wait(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (o)
		return o->Wait();
	return FILE_NOT_FOUND;
}

int Kernel::ObWaitForMultipleObjectsByHandle(int num, unsigned objs[], bool waitAll, int timeout)
{
	Object* objects[num];
	for (int i=0; i<num; i++)
		objects[i] = GetObjectFromHandle(objs[i]);
	return ObWaitForMultipleObjects(num, objects, waitAll, timeout);
}
