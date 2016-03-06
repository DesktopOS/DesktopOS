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
#include <boost/intrusive_ptr.hpp>
#include <muon/sync.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Object;

    typedef boost::intrusive_ptr<Object> ObjectRef;

    class Object : private boost::noncopyable
    {
    public:
        virtual ~Object();
        void Close();
        static ObjectRef Create(const std::string &name = "",
                                unsigned flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        void Delete();
        std::string GetPath();
        virtual uint64_t GetSize();
        ObjectType GetType();
        friend void intrusive_ptr_add_ref(Object *p);
        friend void intrusive_ptr_release(Object *p);
        bool IsDirectory();
        static ObjectRef Open(const std::string &path);
        template<typename T> static boost::intrusive_ptr<T> Open(const std::string &path)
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

        virtual uint64_t Read(char *buffer, uint64_t length, uint64_t start = 0);
        void Reference();
        virtual void Wait();
        bool WaitTimeout(int64_t time);
        virtual uint64_t Write(const char *buffer, uint64_t length = 0, uint64_t start = 0);

    protected:
        explicit Object(const std::string &path = "", unsigned flags = 0);
        void Block();

        template <typename T = Object> boost::intrusive_ptr<T> MakeShared()
        {
            return boost::intrusive_ptr<T>(static_cast<T *>(this));
        }

        void Signal();
        virtual bool TryWait();

        std::atomic<int> m_blockCount;
        std::atomic<unsigned> m_flags;

    private:
        enum Flags
        {
            DeletionInProgress = 1,
            Directory = 2,
            Persistent = 4
        };

        void AddChild(Object *object);
        static ObjectRef InternalOpen(const std::string &path);
        void RemoveChild(Object *object);

        std::map<std::string, Object *> m_children;
        Spinlock m_lock;
        std::string m_name;
        ObjectRef m_parent;
        std::atomic<int> m_refCount;
    };
}
