/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Object manager
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <io.h>
#include <list>
#include <kernel.h>
#include <memory.h>
#include <object.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace std;

Object *obRoot;
unsigned obNextId;
extern Queue* psRunQueue[32];
extern bool psHasFirstTaskRun;


Status Kernel::ObMount(Object* image, const char* directory, const char* filesystem)
{
	char* buf = new char[1024];
	CopyString(buf, "/System/Drivers/", 1024);
	ConcatenateString(buf, filesystem, 1024);
	Driver* fs = (Driver*)Open(buf);
	delete[] buf;
	if (!fs)
		return STATUS_NOT_FOUND;
	if (fs->type != DRIVER)
		return NOT_A_FILESYSTEM;
	if (fs->mount)
		return fs->mount(fs, image, directory);
	else
		return NOT_A_FILESYSTEM;
}

Status Kernel::ObMountByHandle(unsigned objectHandle, const char* directory, const char* filesystem)
{
	Object* image = GetObjectFromHandle(objectHandle);
	if (!image)
		return STATUS_NOT_FOUND;
	return ObMount(image, directory, filesystem);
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
		CopyString(fullPath, GetCurrentProcess()->currentDir, 1024);
		if (fullPath[0] != '/' || fullPath[1] != 0)
			ConcatenateString(fullPath, "/", 1024);
		ConcatenateString(fullPath, relativePath, 1024);
	}
	else
		CopyString(fullPath, relativePath, 1024);

	int last = -1;
	for (int i=0; fullPath[i]; i++)
	{
		if (fullPath[i] == '/')
		{
			if (StringLength(fullPath) >= i + 3 && fullPath[i+1] == '.' && fullPath[i+2] == '.' && (fullPath[i+3] == '/' || !fullPath[i+3]))
			{
				if (last < 0)
					return false;
				CopyString(fullPath + last, fullPath + i + 3, 1024);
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
				CopyString(fullPath + i, fullPath + i + 2, 1024);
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

bool Kernel::GetNextChild(int handle, ObjectInfo* info)
{
	if (!GetCurrentProcess()->handles.count(handle)) {
		return false;
	}
	File* file = GetCurrentProcess()->handles[handle];

	if (file->GetDirectoryIterator() == 0)
		file->SetDirectoryIterator(new ObjectIterator(file->GetObject()));
	Object* ob = file->GetDirectoryIterator()->GetNextChild();
	if (ob == 0)
		return false;
	CopyString(info->name, ob->name, 256);
	info->type = ob->type;
	info->size = ob->size;
	info->isDirectory = ob->canHaveChildren;
	ob->Close();
	return true;
}


/**
 * Initializes the object manager subsystem. This function is meant for
 * internal use only.
 */

void Kernel::PrvInitializeObjectManager()
{
	obNextId = 0;
	obRoot = new Object("/", DIRECTORY);
}

/**
 * Resets an object child tree iterator to the beginning.
 *
 * Parameters
 * --------------------
 *  - handle: Handle of the parent object
 */

void Kernel::Reset(int handle)
{
	if (!GetCurrentProcess()->handles.count(handle)) {
		return;
	}
	File* file = GetCurrentProcess()->handles[handle];

	if (file->GetDirectoryIterator() == 0)
		file->SetDirectoryIterator(new ObjectIterator(file->GetObject()));
	else
		file->GetDirectoryIterator()->Reset();
}

Object* Kernel::ParsePath(char* name, char* buffer, bool query)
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
		if (GetCurrentProcess())
			current = Open(GetCurrentProcess()->currentDir);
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
					CopyString(buffer, temp, 1024);
					ConcatenateString(buffer, (name+i-1), 1024);
					delete[] temp;
					return current;
				}
				delete[] temp;
				return 0;
			}
		}
		else
		{
			temp[t++] = ch;
		}
	}
	temp[t] = 0;

	CopyString(buffer, temp, 1024);
	delete[] temp;
	return current;
}

Object* Kernel::Search(const char* name, Object* dir)
{
	Object* obj;
	if (!dir)
	{
		if (GetCurrentProcess())
			dir = Open(GetCurrentProcess()->currentDir, false);
		else
			dir = obRoot;
	}
	TreeIterator* d = new TreeIterator(dir);
	while ((obj = (Object*)d->GetNextChild()))
	{
		if (CompareString(obj->name, name))
		{
			delete d;
			return obj;
		}
	}
	delete d;
	return 0;
}

Object* Kernel::Open(const char* pth, int flags)
{
	if (pth[0] == '/' && !pth[1])
		return obRoot;

	char* buf = new char[1024];
	char* path = new char[1024];
	Object *dir, *obj = 0;

	if (!ObGetFullPath(path, pth))
	{
		delete[] buf;
		delete[] path;
		SetError(STATUS_NOT_FOUND);
		return 0;
	}
	if (path[0] == '/' && !path[1])
		return obRoot;

	if ((dir = ParsePath(path, buf)))
	{
		if ((obj = Search(buf, dir)))
		{
			//if (obj->deleteInProgress)
			//	return 0;
			obj->refs++;
			if (flags & WAIT)
				obj->Wait();
			delete[] buf;
			delete[] path;
			return obj;
		}
	}
	if ((dir = ParsePath(path, buf, true)))
	{
		if (SUCCESS(dir->Query(buf, QUERY_OPEN, &obj)))
			obj->refs++;
		else
		{
			delete[] buf;
			delete[] path;
			SetError(STATUS_NOT_FOUND);
			return 0;
		}
		//if (obj->deleteInProgress)
		//	return 0;
		if (obj && (flags & WAIT))
			obj->Wait();
		if (flags & OVERWRITE)
			obj->query->Query(obj, QUERY_TRUNCATE, 0, 0, 0);
		delete[] buf;
		delete[] path;
		return obj;
	}
	SetError(STATUS_NOT_FOUND);
	delete[] buf;
	delete[] path;
	return 0;
}

Object* Kernel::ObChangeDirectory(const char* path)
{
	char* newPath;
	if ((StringLength(path) > 1) && (path[StringLength(path)-1] == '/'))
	{
		newPath = new char[StringLength(path) + 1];
		CopyString(newPath, path, StringLength(path));
	}
	else
		newPath = const_cast<char*>(path);

	Object* obj = Open(newPath);
	if (obj)
	{
		if (!obj->canHaveChildren)
		{
			if (newPath != path)
				delete[] newPath;
			throw NotADirectoryException();
		}
		ObGetFullPath(GetCurrentProcess()->currentDir, newPath);
		if (newPath != path)
			delete[] newPath;
		return obj;
	}
	else
	{
		if (newPath != path)
			delete[] newPath;
		throw NotFoundException();
	}
}

Status Kernel::Delete(char* name)
{
	Object* obj = Open(name);
	if (!obj)
		throw NotFoundException();
	Status err = obj->Delete();
	obj->Close();
	return err;
}

AttributeType Kernel::GetAttribute(unsigned handle, char* name, void* buffer, unsigned size)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->GetAttribute(name, buffer, size);
	return ATTRIBUTE_NOT_FOUND;
}

unsigned Kernel::GetAttributeSize(unsigned handle, char* name)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->GetAttributeSize(name);
	return 0;
}

void Kernel::SetAttribute(unsigned handle, char* name, void* buffer, AttributeType type, unsigned size)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		o->SetAttribute(name, buffer, type, size);
}

fileoffset Kernel::SysWrite(int handle, const char* buffer, fileoffset length, fileoffset start)
{
	File* o;
	if ((o = GetFileFromHandle(handle)))
		return o->Write(buffer, length, start);
	return STATUS_INVALID_HANDLE;
}

fileoffset Kernel::SysRead(int handle, char* buffer, fileoffset length, fileoffset start)
{
	File* o;
	if ((o = GetFileFromHandle(handle)))
		return o->Read(buffer, length, start);
	else
		return STATUS_INVALID_HANDLE;
}

int Kernel::GetSize(unsigned handle)
{
	Object* o;
	if ((o = GetObjectFromHandle(handle)))
		return o->GetSize();
	return -2;
}

Object* Kernel::GetObjectFromHandle(int handle)
{
	if (!GetCurrentProcess()->handles.count(handle)) {
		return 0;
	}

	return GetCurrentProcess()->handles[handle]->GetObject();
}

File* Kernel::GetFileFromHandle(int handle)
{
	if (!GetCurrentProcess()->handles.count(handle)) {
		return 0;
	}

	return GetCurrentProcess()->handles[handle];
}

Status Kernel::Close(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (o)
		return o->Close();
	return STATUS_INVALID_HANDLE;
}

Status Kernel::ObDeleteByHandle(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (o)
		return o->Delete();
	return STATUS_INVALID_HANDLE;
}

unsigned Kernel::Create(int type, unsigned param1, unsigned param2, unsigned param3, unsigned param4, unsigned param5)
{
	File* h;
	switch (type)
	{
	case THREAD:
		{
			Process* parent = GetCurrentProcess();
			if (param2)
			{
				Process* p;
				if ((p = (Process*)GetObjectFromHandle(param2)) && p->type == PROCESS)
					parent = p;
			}
			h = new File(new Thread((void(*)())param1, parent, param3, (ThreadPriority)param4, (void(*)())param5));
			break;
		}
	case TIMER:
		h = new File(new Timer((char*)param1, param2, param3));
		break;
	case PROCESS:
		h = new File(new Process((char*)param1, param2, (char**)param3, (Priority)param4));
		break;
	case DRIVER:
		h = new File(new Driver((char*)param1, param2, 0, 0));
		break;
	case EVENT:
		h = new File(new Event((char*)param1, param2, param3));
		break;
	case SEMAPHORE:
		h = new File(new Semaphore((char*)param1, param2, param3));
		break;
	case MAPPING:
		{
			Object* o = (Object*)GetObjectFromHandle(param2);
			if (!o)
				o = 0;
			h = new File(new Mapping((const char*)param1, o, param3, param4));
			break;
		}
	default:
		h = new File(new Object((char*)(param1), param2));
	}
	GetCurrentProcess()->handles[h->GetHandle()] = h;
	return h->GetHandle();
}

void Kernel::GetCurrentDirectory(char* path)
{
	GetCurrentProcess()->GetWorkingDirectory(path);
}

unsigned Kernel::ObGetNameByHandle(unsigned handle, char* buffer)
{
	Object* o = GetObjectFromHandle(handle);
	if (!o)
		return 0;
	return o->GetName(buffer);
}

unsigned Kernel::ObGetIDByHandle(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (!o)
		return 0;
	return o->GetID();
}

AttributeType Kernel::GetNextAttribute(unsigned handle, char* name, void* buffer, unsigned size)
{
	if (!GetCurrentProcess()->handles.count(handle)) {
		return ATTRIBUTE_NOT_FOUND;
	}
	File* file = GetCurrentProcess()->handles[handle];

	if (file->attributeIterator == file->GetObject()->attributes.end())
		return ATTRIBUTE_NOT_FOUND;
	Attribute& attrib = *(file->attributeIterator);

	if (attrib.type == STRING)
		CopyString((char*)buffer, (char*)attrib.data, size);
	else if (attrib.type == INTEGER || attrib.type == BOOLEAN)
	{
		unsigned* num = (unsigned*)buffer;
		*num = (unsigned)attrib.data;
	}
	else
		memcpy(buffer, attrib.data, (size < attrib.size ? size : attrib.size));
	CopyString(name, attrib.name, 256);
	++(file->attributeIterator);
	return attrib.type;
}

void Kernel::ResetAttributes(unsigned handle)
{
	if (!GetCurrentProcess()->handles.count(handle)) {
		return;
	}
	File* file = GetCurrentProcess()->handles[handle];

	file->attributeIterator = file->GetObject()->attributes.begin();
}

Status Kernel::ObSetNameByHandle(unsigned handle, const char* buffer)
{
	Object* o = GetObjectFromHandle(handle);
	if (!o)
		return STATUS_INVALID_HANDLE;
	return o->SetName(buffer);
}

Status Kernel::Wait(unsigned handle)
{
	Object* o = GetObjectFromHandle(handle);
	if (o)
		return o->Wait();
	return STATUS_NOT_FOUND;
}

int Kernel::ObWaitForMultipleObjectsByHandle(int num, unsigned objs[], bool waitAll, int timeout)
{
	Object* objects[num];
	for (int i=0; i<num; i++)
		objects[i] = GetObjectFromHandle(objs[i]);
	return ObWaitForMultipleObjects(num, objects, waitAll, timeout);
}
