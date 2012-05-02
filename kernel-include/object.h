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
#include <kernel.h>
#include <list>
#include <map>
#include <vector>

typedef long long fileoffset;
#define MAKE_OBJECT_RAII(x) std::shared_ptr<Object>(x, std::mem_fun(&Object::Close));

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

	class Object : private Uncopyable
	{
	public:
        Object(int flags);
		virtual ~Object();

        void Close();
        void Delete();
        std::string GetName();
        virtual fileoffset GetSize();
        ObjectType::Enum GetType();
        bool IsDirectory();
        virtual fileoffset Query(void* path, QueryType type, void* buffer, fileoffset length, fileoffset start);
		virtual fileoffset Read(char* buffer, fileoffset length, fileoffset start = 0);
        void Reference();
        virtual fileoffset Write(const char* buffer, fileoffset length = -1, fileoffset start = 0);

		/*AttributeType GetAttribute(const char* name, void* buffer, unsigned size);
		
		unsigned GetAttributeSize(char* name);
		unsigned GetID();
		void SetAttribute(const char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
		Status SetName(const char* name);
		virtual Status Wait();*/

	private:
        enum Flags
        {
            DeletionInProgress = 1,
            Directory = 2,
            Temporary = 4
        };

        int m_flags;
        std::string m_name;
        Object* m_queryHandler;
        unsigned m_refCount;

		/*std::vector<Attribute> attributes;
		void* extra;
		unsigned id;
		char name[1024];
		Object* query;
		int refs;
		int size;
		bool canHaveChildren;
		bool deleteInProgress;
		bool wait;
		bool persistent;*/
	};

    typedef std::shared_ptr<Object> ObjectRAII;

    class ObjectManager
	{
	public:
        typedef void* ValidationToken;
        
        static void Add(const std::string& path, Object* object, ValidationToken token);
		static void Initialize();
        static ObjectRAII OpenFromValidationToken(ValidationToken token);

        static ValidationToken ValidatePath(
            const std::string& path,
            bool* alreadyExists,
            bool* isDirectory);

        static Lock::Token GlobalLock;

    private:
        class ObjectContainer
        {
            friend class ObjectManager;

        public:
            ObjectContainer(Object* object);

        private:
            Object* m_object;
            std::map<std::string, ObjectContainer*> m_containerMap;
        };

        static ObjectContainer* m_root;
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
		ObjectType::Enum type;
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

    ObjectRAII CreateObject(const std::string& name = "",
                            int flags = 0,
                            CreateObjectMode::Enum createMode = CreateObjectMode::CreateOnly);

	Status Delete(char* name);
	AttributeType GetAttribute(unsigned handle, char* name, void* buffer, unsigned size);
	unsigned GetAttributeSize(unsigned handle, char* name);
	void GetCurrentDirectory(char* path);
	File* GetFileFromHandle(int handle);
	AttributeType GetNextAttribute(unsigned handle, char* name, void* buffer, unsigned size);
	bool GetNextChild(int handle, ObjectInfo* info);
	Object* GetObjectFromHandle(int handle);
	int GetSize(unsigned handle);
	ObjectRAII Open(const std::string& path);
	File* OpenFile(const char* name, int mode, int flags = 0);
	int SysOpenFile(const char* name, int mode, int flags, ObjectType::Enum* type);
	Object* ParsePath(char* name, char* buffer, bool query = false);
	void Reset(int handle);
	void ResetAttributes(unsigned handle);
	Object* Search(const char* name, Object* dir = 0);
	void SetAttribute(unsigned handle, char* name, void* buffer, AttributeType type=STRING, unsigned size=0);
	Status Wait(unsigned);
	fileoffset SysSeek(int handle, fileoffset position, int mode);
}

#endif
