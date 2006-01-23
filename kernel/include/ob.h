/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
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
	class Attribute : public Item
	{
	public:
		Attribute(char* name, void* data, AttributeType type=STRING, unsigned size=0);
	
		char* name;
		void* data;
		unsigned size;
		AttributeType type;
	};

	/*class ObjectCopy// : public Tree, public Item
	{
	public:
		ObjectCopy();
		~ObjectCopy();
	
		LinkedList* attributes;
		void* extra;
		unsigned id;
		char name[256];
		ObjectCopy* query;
		unsigned refs;
		int size;
		ObjectType type;
		bool wait;
	};*/
	
	class Object : public Tree, public Item
	{
	public:
		Object();
		Object(char*);
		~Object();

		Status Close();
		Status Create();
		virtual Status Delete();
		AttributeType GetAttribute(char* name, void* buffer);
		int GetSize();
		unsigned GetAttributeSize(char* name);
		unsigned GetID();
		void GetName(char* name);
		virtual Object* Query(void* object, QueryType type=QUERY_OPEN, unsigned char* buffer=0, int start=0, int length=-1);
		virtual Status Read(unsigned char*, int start=0, int length=-1);
		void SetAttribute(char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
		Status SetName(char*);
		Status Wait();
		virtual Status Write(char* buffer, int start=0, int length=-1);
	
		LinkedList* attributes;
		void* extra;
		unsigned id;
		char name[256];
		Object* query;
		unsigned refs;
		int size;
		ObjectType type;
		bool wait;
	};

	class Link : public Object
	{
	public:
		Link(char* name, char* link);

		char link[256];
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
		extern "C"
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
			AttributeType GetNextAttribute(unsigned handle, char* name, void* buffer);
			bool GetNextChild(unsigned handle, ObjectInfo* info);
			Object* GetObjectFromHandle(unsigned handle);
			int GetSize(unsigned handle);
			void Initialize();
			Object* Open(char*, bool wait=true);
			unsigned OpenHandle(char*, int* type, bool wait=true);
			Object* ParsePath(char* name, char* buffer, bool query = false);
			Status Read(unsigned handle, unsigned char* buffer, int start=0, int length=-1);
			void Reset(unsigned handle);
			void ResetAttributes(unsigned handle);
			Object* Search(char* name, Object* dir = 0);
			void SetAttribute(unsigned handle, char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
			Status Write(unsigned handle, char* text);
		}
	}
}

#endif
