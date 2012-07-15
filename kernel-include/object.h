/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <kernel.h>
#include <list>
#include <map>
#include <runtime.h>
#include <vector>

#define MAKE_OBJECT_RAII(x) std::shared_ptr<Object>(x, std::mem_fun(&Object::Close));

namespace Kernel
{
    using namespace Desktop;
    class Object;

    typedef std::shared_ptr<Object> ObjectRAII;

    class Object : private Uncopyable
    {
    public:
        enum class QueryType
        {
            Open,
            GetNextChild,
            Read,
            Write,
            Truncate
        };

        Object(int flags);
        virtual ~Object();

        void Close();

        static ObjectRAII Create(const std::string& name = "",
                                 int flags = 0,
                                 CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        void Delete();
        std::string GetName();
        virtual long long GetSize();
        ObjectType GetType();
        bool IsDirectory();
        virtual long long Query(void* path, QueryType type, void* buffer, long long length, long long start);
        virtual long long Read(char* buffer, long long length, long long start = 0);
        void Reference();
        virtual long long Write(const char* buffer, long long length = -1, long long start = 0);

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
    };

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

    Object* ObChangeDirectory(const char* path);
    int ObCreateFileFromObject(Object* object);
    bool ObGetFullPath(char* fullPath, const char* relativePath);
    unsigned ObGetIDByHandle(unsigned handle);
    unsigned ObGetNameByHandle(unsigned handle, char* buffer);
    bool ObRemoveThreadWaitForObject(Object* obj, int maxToRemove = -1);
    int ObWaitForMultipleObjects(int num, Object* objs[], bool waitAll = false, int timeout = -1);
    int ObWaitForMultipleObjectsByHandle(int num, unsigned objs[], bool waitAll = false, int timeout = -1);
    unsigned GetAttributeSize(unsigned handle, char* name);
    void GetCurrentDirectory(char* path);
    Object* GetObjectFromHandle(int handle);
    int GetSize(unsigned handle);
    ObjectRAII Open(const std::string& path);
    Object* ParsePath(char* name, char* buffer, bool query = false);
    void Reset(int handle);
    void ResetAttributes(unsigned handle);
    Object* Search(const char* name, Object* dir = 0);
    long long SysSeek(int handle, long long position, int mode);
}