/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Object manager
* Desktop Core Component
****************************************/

#include <const.h>
#include <ob.h>
#include <rtl.h>
#include <io.h>
using namespace Kernel;
using namespace Kernel::Ob;

ObjectStore object[512];
unsigned int nextId, currentDirectory;

Object::Object()
{
	id = 0;
}

Object::Object(char* path, bool action)
{
	this->path = path;
	id = 0;
	open = 0;
	control = 0;
	write = 0;
	if (action)
	{
        if (Open() == -5)
			Create();
	}
}

int Object::Create()
{
	char name[256];
	int dir = ParsePath(path, name);
	if (dir == -1)
		return dir;
	for (int n=0; n<nextId; n++)
	{
		if (object[n].id && object[n].parentId == dir && Rtl::CompareString(name, object[n].name))
			return STATUS_DUPLICATE_FILE;
	}
	object[nextId].id = nextId;
	object[nextId].parentId = dir;
	Rtl::CopyString(name, object[nextId].name);
	object[nextId].open = open;
	object[nextId].control = control;
	object[nextId].write = write;
	//if (object[nextId].open)
	//	object[nextId].open(nextId);
	id = nextId;
	return nextId++;
}

int Object::Open()
{
	char name[256];
	int dir = ParsePath(path, name);
	if (dir == -1)
		return dir;
	for (int n=0; n<nextId; n++)
	{
		if (object[n].id && object[n].parentId == dir && Rtl::CompareString(name, object[n].name))
		{
			id = object[n].id;
			open = object[n].open;
			control = object[n].control;
			if (!object[n].open)
			{
				int prevDir = dir;
				while (prevDir != 0)
				{
					if (object[prevDir].open)
						return object[prevDir].open(n);
					else
						prevDir = object[prevDir].parentId;
				}
			}
			return object[n].open(n);
		}
	}
	return STATUS_FILE_NOT_FOUND;
}

int Object::AssociateHandler(ObjectHandler handler)
{
	open = handler.open;
	control = handler.control;
	write = handler.write;
	if (id)
	{
		object[id].open = open;
		object[id].control = control;
		object[id].write = write;
	}
}

int Object::Write(char* text)
{
	if (!object[id].write)
	{

		int prevDir = object[id].parentId;
		while (prevDir != 0)
		{
			if (object[prevDir].write)
				return object[prevDir].write(id, text);
			else
				prevDir = object[prevDir].parentId;
		}
	}
	return object[id].write(id, text);
}

int Ob::CreateDirectory(char* path, ObjectHandler handler)
{
	char name[256];
	int dir = ParsePath(path, name);
	if (dir == -1)
		return STATUS_DIRECTORY_NOT_FOUND;
	for (int n=0; n<nextId; n++)
	{
		if (object[n].id && object[n].parentId == dir && Rtl::CompareString(name, object[n].name))
			return STATUS_DUPLICATE_DIRECTORY;
	}
	object[nextId].id = nextId;
	object[nextId].parentId = dir;
	Rtl::CopyString(name, object[nextId].name);
	object[nextId].open = handler.open;
	object[nextId].control = handler.control;
	object[nextId].write = handler.write;
	return nextId++;
}

int Ob::ChangeDirectory(char* path)
{
	char name[256];
	int dir = ParsePath(path, name);
	if (dir == -1)
		return STATUS_DIRECTORY_NOT_FOUND;
	for (int n=0; n<nextId; n++)
	{
		if (object[n].id && object[n].parentId == dir && Rtl::CompareString(name, object[n].name))
		{
            currentDirectory = n;
			return n;
		}
	}
	return STATUS_DIRECTORY_NOT_FOUND;
}

int Ob::ParsePath(char* name, char* buffer)
{
	unsigned char ch;
	int i, t = 0, dir, oldDir;
	char temp[256];
	temp[0] = 0;
	
	if (name[0] == '/')
	{
		dir = 0;
		i = 1;
	}
	else
	{
		dir = currentDirectory;
		i = 0;
	}
	oldDir = dir;
	
	while (ch = name[i++])
	{
		if (ch == '/')
		{
			oldDir = dir;
			temp[t] = 0;
			for (int n=0; n<nextId; n++)
			{
				if (object[n].id && object[n].parentId == dir && Rtl::CompareString(object[n].name, temp))
				{
					dir = object[n].id;
					break;
				}
			}
			if (oldDir == dir)
				return STATUS_DIRECTORY_NOT_FOUND;
			temp[0] = 0;
			t = 0;
		}
		else
		{
			temp[t++] = ch;
		}
	}
	temp[t] = 0;
	Rtl::CopyString(temp, buffer);
	return dir;
}

int Object::Control(int request, ...)
{
	va_list args;
	va_start(args, request);
	va_end(args);
	//if (object[id].control)
	//	return object[id].control(id, request, param1, param2);
}	

void Ob::Initialize()
{
	nextId = 0;
	currentDirectory = 0;
	ObjectHandler handler;
	handler.open = 0;
	handler.control = 0;
	handler.write = 0;
	CreateDirectory("/", handler);
}
