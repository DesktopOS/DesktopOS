/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <atomic>
#include <map>
#include <string>
#include <muon/sync.h>

namespace Muon::Kernel
{
    class Object;
    struct ObjectContainer;

    typedef std::shared_ptr<Object> ObjectRef;

    class Object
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

        explicit Object(int flags);
        virtual ~Object();
        void Close();
        static ObjectRef Create(const std::string& name = "",
                                int flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        void Delete();
        template<typename T> T GetAttribute(const std::string& name)
        {
            throw IncorrectTypeException();
        }

        std::string GetPath();
        virtual long long GetSize();
        ObjectType GetType();
        bool IsDirectory();
        static ObjectRef Open(const std::string& path);
        template<typename T> static std::shared_ptr<T> Open(const std::string& path)
        {
            auto object = std::dynamic_pointer_cast<T>(Open(path));
            if (object)
            {
                return object;
            }
            else
            {
                throw IncorrectTypeException();
            }
        }

        virtual long long Query(void* object,
                                QueryType type,
                                void* buffer,
                                long long length,
                                long long start);

        virtual long long Read(char* buffer, long long length, long long start = 0);
        void Reference();
        void SetAttribute(const std::string& name, long long value);
        void SetAttribute(const std::string& name, const std::string& value);
        void SetQueryHandler(ObjectRef handler);
        virtual void Wait();
        bool WaitTimeout(long long time);
        virtual long long Write(const char* buffer, long long length = -1, long long start = 0);

    protected:
        void Block();
        void Signal();
        virtual bool TryWait();

        std::atomic<int> blockCount;
        std::atomic<int> flags;

    private:
        enum Flags
        {
            DeletionInProgress = 1,
            Directory = 2,
            Temporary = 4
        };

        static void AddToNamespace(const std::string &path,
                                   Object *object,
                                   ObjectContainer *container);

        ObjectRef MakeShared();
        static ObjectRef OpenFromContainer(ObjectContainer *container);

        ObjectContainer* container;
        std::map<std::string, long long> intAttributes;
        Spinlock lock;
        ObjectRef queryHandler;
        std::atomic<int> refCount;
        std::map<std::string, std::string> stringAttributes;
    };

    template<> long long Object::GetAttribute<long long>(const std::string& name);
    template<> std::string Object::GetAttribute<std::string>(const std::string& name);
}
