/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Object manager
* Desktop Core Component
****************************************/

#ifndef OB_H_131F182
#define OB_H_131F182

#include <rtl.h>
#include <const.h>

namespace Kernel
{
	class Object : public Tree, public ListItem
	{
	public:
		Object();
		Object(char*);
		Status Create();
		Status Wait();
		char* GetName();
		Status SetName(char*);
		unsigned GetID();
		virtual Object* Query(char*);
		virtual Status Write(char*);
		Status Read(char*);
		Status Close();
	
		unsigned id;
		char name[256];
		ObjectType type;
		bool wait;
	};
	
	namespace Ob
	{
		Object* ChangeDirectory(char* path);
		Object* ParsePath(char* name, char* buffer, bool query = false);
		void Initialize();
		Object* Search(char* name, Object* dir = 0);
		Object* Open(char*, bool wait=true);
		unsigned OpenHandle(char*, int* type, bool wait=true);
		Status Delete(Object*);
		Status Write(unsigned handle, char* text);
		Object* GetObjectFromHandle(unsigned handle);
		unsigned Create(int type, unsigned param1, unsigned param2);
	}
}

#endif
