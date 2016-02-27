/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <boost/core/noncopyable.hpp>
#include <muon/sync.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Object;
    struct ObjectContainer;

    typedef std::shared_ptr<Object> ObjectRef;

    class Object : private boost::noncopyable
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

        explicit Object(unsigned flags);
        virtual ~Object();
        void Close();
        static ObjectRef Create(const std::string &name = "",
                                unsigned flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        void Delete();
        template<typename T> T GetAttribute(const std::string& name)
        {
            throw IncorrectTypeException();
        }

        std::string GetPath();
        virtual uint64_t GetSize();
        ObjectType GetType();
        bool IsDirectory();
        static ObjectRef Open(const std::string &path);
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

        virtual uint64_t Query(void *object,
                               QueryType type,
                               void *buffer,
                               uint64_t length,
                               uint64_t start);

        virtual uint64_t Read(char *buffer, uint64_t length, uint64_t start = 0);
        void Reference();
        void SetAttribute(const std::string &name, int64_t value);
        void SetAttribute(const std::string &name, const std::string &value);
        void SetQueryHandler(ObjectRef handler);
        virtual void Wait();
        bool WaitTimeout(int64_t time);
        virtual uint64_t Write(const char *buffer, uint64_t length = 0, uint64_t start = 0);

    protected:
        static void AddToNamespace(const std::string &path,
                                   Object *object,
                                   ObjectContainer *container);

        void Block();
        void Signal();
        virtual bool TryWait();

        std::atomic<int> m_blockCount;
        std::atomic<unsigned> m_flags;

    private:
        enum Flags
        {
            DeletionInProgress = 1,
            Directory = 2,
            Temporary = 4
        };

        ObjectRef MakeShared();
        static ObjectRef OpenFromContainer(ObjectContainer *container);

        ObjectContainer *m_container;
        std::map<std::string, int64_t> m_intAttributes;
        Spinlock m_lock;
        ObjectRef m_queryHandler;
        std::atomic<int> m_refCount;
        std::map<std::string, std::string> m_stringAttributes;
    };

    template<> int64_t Object::GetAttribute<int64_t>(const std::string &name);
    template<> std::string Object::GetAttribute<std::string>(const std::string &name);
}
