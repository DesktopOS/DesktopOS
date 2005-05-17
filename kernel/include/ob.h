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
		Status Close();
		Status Create();
		Status Delete();
		unsigned GetID();
		char* GetName();
		virtual Object* Query(char*);
		virtual Status Read(char*);
		Status SetName(char*);
		Status Wait();
		virtual Status Write(char*);
	
		unsigned id;
		char name[256];
		unsigned refs;
		Status status;
		ObjectType type;
		bool wait;
	};

	typedef struct
	{
		char name[256];
		ObjectType type;
	} ObjectInfo;
	
	namespace Ob
	{
		Object* ChangeDirectory(char* path);
		unsigned Create(int type, unsigned param1, unsigned param2, unsigned param3);
		Status Delete(Object*);
		Object* GetCurrentDirectory();
		unsigned GetCurrentDirectoryHandle();
		void GetNameFromHandle(unsigned handle, char* buffer);
		bool GetNextChild(unsigned handle, ObjectInfo* info);
		Object* GetObjectFromHandle(unsigned handle);
		Status GetStatus(unsigned handle);
		void Initialize();
		Object* Open(char*, bool wait=true);
		unsigned OpenHandle(char*, int* type, bool wait=true);
		Object* ParsePath(char* name, char* buffer, bool query = false);
		Status Read(unsigned handle, char* buffer);
		void Reset(unsigned handle);
		Object* Search(char* name, Object* dir = 0);
		Status Write(unsigned handle, char* text);
	}
}

#endif
