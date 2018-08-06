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
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <muon/syncbase.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Object;
    class Thread;
    struct WaitBlock;

    typedef boost::intrusive_ptr<Object> ObjectRef;
    typedef std::shared_ptr<WaitBlock> WaitBlockRef;

    class ExportType Object : private boost::noncopyable
    {
    public:
        enum class AttributeFlags
        {
            None = 0,
            CreateOnly = 1,
            ReplaceOnly = 2
        };

        enum class CreateFlags
        {
            None = 0,
            CreateOnly = 1,
            OpenOnly = 2,
            Persistent = 4,
            Directory = 8
        };

        Export virtual ~Object();
        Export void Close();
        Export static ObjectRef Create(const std::string &name = "",
                                       CreateFlags flags = CreateFlags::None);

        Export void Delete();
        Export virtual size_t GetAttribute(const std::string &name, void *buffer, size_t length);
        Export virtual std::vector<std::string> GetAttributeList();
        Export const std::string &GetName() const;
        Export std::string GetPath() const;
        Export virtual uint64_t GetSize() const;
        Export friend void intrusive_ptr_add_ref(Object *p);
        Export friend void intrusive_ptr_release(Object *p);
        Export bool IsDirectory() const;
        Export static ObjectRef Open(const std::string &path);
        template<typename T> static boost::intrusive_ptr<T> Open(const std::string &path)
        {
            auto object = boost::dynamic_pointer_cast<T>(Open(path));
            if (object)
            {
                return object;
            }
            else
            {
                throw IncorrectTypeException();
            }
        }

        Export virtual uint64_t Read(void *buffer, uint64_t length, uint64_t start = 0);
        Export void Reference();
        Export virtual void SetAttribute(const std::string &name,
                                         const void *buffer = nullptr,
                                         size_t length = 0,
                                         AttributeFlags flags = AttributeFlags::None);

        Export bool Wait(int64_t timeout = -1);
        Export static int WaitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);
        Export virtual uint64_t Write(const void *buffer, uint64_t length, uint64_t start = 0);

        friend class Thread;

    protected:
        enum class AttributeNamespace
        {
            Device,
            System,
            User
        };

        enum InternalFlags
        {
            None = 0,
            DeletionInProgress = 1,
            Directory = 2,
            Persistent = 4,
            WaitableNotify = 8,
            WaitableSync = 0x10,
        };

        Export explicit Object(const std::string &path = "",
                               InternalFlags flags = InternalFlags::None,
                               int signal = 0);

        Export std::vector<std::string> &GetAttributeList(std::vector<std::string> &list);
        Export void InitializationComplete();

        template <typename T = Object> boost::intrusive_ptr<T> MakeShared()
        {
            return boost::intrusive_ptr<T>(static_cast<T *>(this));
        }

        Export std::pair<AttributeNamespace, std::string> ParseAttributeName(
                                                              const std::string &name);

        Export int Signal(int count = 1, int maxCount = INT_MAX);
        Export void Unsignal();

        Spinlock m_lock;

    private:
        void AddChild(Object *object);
        static ObjectRef InternalOpen(const std::string &path);
        void RemoveChild(Object *object);
        void Wake(int count);

        std::map<std::string, Object *> m_children;
        std::atomic<std::underlying_type<InternalFlags>::type> m_flags;
        std::string m_name;
        ObjectRef m_parent;
        std::atomic<int> m_refCount;
        int m_signal;
        std::set<WaitBlockRef> m_waiters;
    };
}

namespace Muon
{
    Flags(Kernel::Object::AttributeFlags);
    Flags(Kernel::Object::CreateFlags);
    Flags(Kernel::Object::InternalFlags);
}
