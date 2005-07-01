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
	class Attribute : public ListItem
	{
	public:
		Attribute(char* name, void* data, AttributeType type=STRING, unsigned size=0);
	
		char* name;
		void* data;
		unsigned size;
		AttributeType type;
	};
	
	class Object : public Tree, public ListItem
	{
	public:
		Object();
		Object(char*);
		Status Close();
		Status Create();
		virtual Status Delete();
		bool GetBooleanAttribute(char* name);
		Status GetDataAttribute(char* name);
		unsigned GetIntegerAttribute(char* name);
		Status GetStringAttribute(char* name);
		unsigned GetAttributeSize(char* name);
		unsigned GetID();
		void GetName(char* name);
		virtual Object* Query(void* object, QueryType type=QUERY_OPEN, unsigned char* buffer=0);
		virtual Status Read(unsigned char*);
		void SetAttribute(char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
		Status SetName(char*);
		Status Wait();
		virtual Status Write(char*);
	
		LinkedList* attributes;
		unsigned id;
		char name[256];
		Object* query;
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
		AttributeType GetAttribute(unsigned handle, char* name, void* buffer);
		unsigned GetAttributeSize(unsigned handle, char* name);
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
		void SetAttribute(unsigned handle, char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
		Status Write(unsigned handle, char* text);
	}
}

#endif
