/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Object manager
* Desktop Core Component
****************************************/

#ifndef OB_H_131F182
#define OB_H_131F182

#include <runtime.h>
#include <const.h>
#include <list>
#include <map>
#include <vector>

typedef long long fileoffset;

namespace Kernel
{
	class Attribute
	{
	public:
		Attribute(const char* name, void* data, AttributeType type=STRING, unsigned size=0);
		Attribute(const char* name);
		Attribute();
		//~Attribute();
		bool operator==(const char* rcp);
		bool operator== (const Attribute& rhs);
		bool operator< (const Attribute& rhs);

		char* name;
		void* data;
		unsigned size;
		AttributeType type;
	};

	class Object : public Tree, public Item
	{
	public:
        enum Type
	    {
		    OBJECT = 1,
		    DEVICE = 2,
		    THREAD = 3,
		    TIMER = 4,
		    PROCESS = 5,
		    DRIVER = 6,
		    LINK = 7,
		    EVENT = 8,
		    SEMAPHORE = 9,
		    MAPPING = 10
	    };

		Object(const char* path = 0, int flags = (OpenFlags)0);
		virtual ~Object();

		virtual Status Close();
		virtual Status Create();
		virtual Status Delete();
		AttributeType GetAttribute(const char* name, void* buffer, unsigned size);
		int GetSize();
		unsigned GetAttributeSize(char* name);
		unsigned GetID();
		unsigned GetName(char* name);
        Type GetType();
		virtual fileoffset Query(void* object, QueryType type=QUERY_OPEN, void* buffer = 0, fileoffset length = -1, fileoffset start = 0);
		virtual fileoffset Read(char* buffer, fileoffset length, fileoffset start = 0);
		void SetAttribute(const char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
		Status SetName(const char* name);
		virtual Status Wait();
		virtual fileoffset Write(const char* buffer, fileoffset length=-1, fileoffset start=0);

		std::vector<Attribute> attributes;
		void* extra;
		unsigned id;
		char name[1024];
		Object* query;
		int refs;
		int size;
		bool canHaveChildren;
		bool deleteInProgress;
		bool wait;
		bool persistent;

	protected:
		virtual Status DoDelete();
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
			unsigned index;
	};

	class File
	{
	public:
		File(Object* object, int mode = 0xFFFFFFFF, int flags = 0, int handle=-1);
		~File();
		bool operator==(const int& rhs);

		Status Close();
		Status Delete();
		ObjectIterator* GetDirectoryIterator();
		int GetHandle();
		int GetID();
		char* GetName(char* name);
		Object* GetObject();
		fileoffset Read(char* buffer, fileoffset length, fileoffset start = -1);
		Status Rename(const char* name);
		fileoffset Seek(fileoffset position, int mode);
		ObjectIterator* SetDirectoryIterator(ObjectIterator* itr);
		Status Wait();
		fileoffset Write(const char* buffer, fileoffset length=-1, fileoffset start=-1);

		std::vector<Attribute>::iterator attributeIterator;

	private:
		ObjectIterator* directoryIterator;
		int handle, mode;
		Object* object;
		fileoffset position;
	};

	class Link : public Object
	{
	public:
		Link(char* name, char* link);

		char link[256];
	};

	typedef struct
	{
		char name[256];
		Object::Type type;
		int size;
		bool isDirectory;
	} ObjectInfo;

	Object* ObChangeDirectory(const char* path);
	int ObCreateFileFromObject(Object* object);
	Status ObDeleteByHandle(unsigned handle);
	bool ObGetFullPath(char* fullPath, const char* relativePath);
	unsigned ObGetIDByHandle(unsigned handle);
	unsigned ObGetNameByHandle(unsigned handle, char* buffer);
	Status ObMount(Object* image, const char* directory, const char* filesystem);
	Status ObMountByHandle(unsigned imageHandle, const char* directory, const char* filesystem);
	bool ObRemoveThreadWaitForObject(Object* obj, int maxToRemove = -1);
	Status ObSetNameByHandle(unsigned handle, const char* buffer);
	int ObWaitForMultipleObjects(int num, Object* objs[], bool waitAll = false, int timeout = -1);
	int ObWaitForMultipleObjectsByHandle(int num, unsigned objs[], bool waitAll = false, int timeout = -1);

	Status Close(unsigned handle);
	Object* CreateObject(const std::string& name="", int flags=0, CreateObjectMode createMode=CREATE_ONLY);
	Status Delete(char* name);
	AttributeType GetAttribute(unsigned handle, char* name, void* buffer, unsigned size);
	unsigned GetAttributeSize(unsigned handle, char* name);
	void GetCurrentDirectory(char* path);
	File* GetFileFromHandle(int handle);
	AttributeType GetNextAttribute(unsigned handle, char* name, void* buffer, unsigned size);
	bool GetNextChild(int handle, ObjectInfo* info);
	Object* GetObjectFromHandle(int handle);
	int GetSize(unsigned handle);
	void PrvInitializeObjectManager();
	Object* Open(const char* name, int flags = 0);
	File* OpenFile(const char* name, int mode, int flags = 0);
	int SysOpenFile(const char* name, int mode, int flags, Object::Type* type);
	Object* ParsePath(char* name, char* buffer, bool query = false);
	void Reset(int handle);
	void ResetAttributes(unsigned handle);
	Object* Search(const char* name, Object* dir = 0);
	void SetAttribute(unsigned handle, char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
	Status Wait(unsigned);
	fileoffset SysSeek(int handle, fileoffset position, int mode);
}

#endif
