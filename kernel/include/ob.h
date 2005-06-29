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
		virtual Status Delete();
		unsigned GetID();
		void GetName(char* name);
		virtual Object* Query(char*);
		virtual Status Read(char*);
		Status SetName(char*);
		Status Wait();
		virtual Status Write(char*);
	
		unsigned id;
		char name[256];
		unsigned refs;
		ObjectType type;
		bool wait;
	};
	
	class ObjectIterator
	{
		public:
			ObjectIterator(Object* parent);
			void Reset();
			Object* GetNextChild(bool loop = false);
			void SetParent(Object* parent);
		private:
			Object* current;
			Object* parent;
	};

	typedef struct
	{
		char name[256];
		ObjectType type;
	} ObjectInfo;
	
	namespace Ob
	{
		Object* ChangeDirectory(char* path);
		void Close(unsigned handle);
		unsigned Create(int type, unsigned param1, unsigned param2, unsigned param3, unsigned param4);
		Status Delete(char* name);
		void GetCurrentDirectory(char* path);
		void GetFullPath(char* name, char* path);
		void GetNameFromHandle(unsigned handle, char* buffer);
		bool GetNextChild(unsigned handle, ObjectInfo* info);
		Object* GetObjectFromHandle(unsigned handle);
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
