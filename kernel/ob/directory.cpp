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
using namespace Kernel;
using namespace Kernel::Ob;

ObjectStore object[512];
unsigned int nextId, currentDirectory;

Object::Object()
{
	id = 0;
}

Object::Object(char* path)
{
	this->path = path;
	id = 0;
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
			return STATUS_DUPLICATE_FILE;
	}
	object[nextId].id = nextId;
	object[nextId].parentId = dir;
	Rtl::CopyString(name, object[nextId].name);
	//if (&object[dir].handler.open)
	//	object[dir].handler.open(nextId);
	id = nextId;
	return nextId++;
}

int Object::AssociateHandler(ObjectHandler handler)
{
	object[id].open = handler.open;
	object[id].control = handler.control;
}

int Object::Write(char* text)
{
	return object[id].control(id, OB_WRITE, 0, 0, 0, 0);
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
	return nextId++;
}

int Ob::ChangeDirectory(char* path)
{
	char name[256];
	int dir = ParsePath(path, name);
	if (dir == -1)
		return STATUS_DIRECTORY_NOT_FOUND;
	currentDirectory = dir;
	return dir;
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

int Object::Control(int request, unsigned param1, unsigned param2, unsigned param3, int (*param4)(int, int, unsigned, unsigned, unsigned))
{
	return object[id].control(id, request, param1, param2, param3, param4);
}	

void Ob::Initialize()
{
	nextId = 0;
	currentDirectory = 0;
	ObjectHandler hand;
	CreateDirectory("/", hand);
}
