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
#include <string>
#include <vector>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <muon/sync.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Object;
    class Semaphore;
    class Thread;

    typedef boost::intrusive_ptr<Object> ObjectRef;
    typedef boost::intrusive_ptr<Semaphore> SemaphoreRef;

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
        friend void intrusive_ptr_add_ref(Object *p);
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
                                         const void *buffer,
                                         size_t length,
                                         AttributeFlags flags = AttributeFlags::None);

        Export virtual bool TryWait();
        Export virtual void Wait();
        Export bool WaitTimeout(int64_t time);
        Export virtual uint64_t Write(const void *buffer, uint64_t length, uint64_t start = 0);

    protected:
        enum class AttributeNamespace
        {
            Device,
            System,
            User
        };

        Export explicit Object(const std::string &path = "", CreateFlags flags = CreateFlags::None);
        Export void Block();
        Export std::vector<std::string> &GetAttributeList(std::vector<std::string> &list);

        template <typename T = Object> boost::intrusive_ptr<T> MakeShared()
        {
            return boost::intrusive_ptr<T>(static_cast<T *>(this));
        }

        Export std::pair<AttributeNamespace, std::string> ParseAttributeName(
                                                              const std::string &name);

        Export void Wake(unsigned count = 1);

    private:
        enum InternalFlags
        {
            DeletionInProgress = 1,
            Directory = 2,
            Persistent = 4
        };

        void AddChild(Object *object);
        static ObjectRef InternalOpen(const std::string &path);
        void RemoveChild(Object *object);

        std::map<std::string, Object *> m_children;
        std::atomic<std::underlying_type<InternalFlags>::type> m_flags;
        Spinlock m_lock;
        std::string m_name;
        ObjectRef m_parent;
        std::atomic<int> m_refCount;
        std::list<Thread *> m_waiters;
    };

    //
    // Included here due to circular header references.
    //

    class ExportType Semaphore : public Object
    {
    public:
        Export static SemaphoreRef Create(int initialCount,
                                          int maxCount,
                                          const std::string &path = "",
                                          CreateFlags flags = CreateFlags::None);

        Export int Release(int count = 1);
        Export bool TryWait() override;
        Export void Wait() override;

    private:
        Semaphore(int initialCount, int maxCount, const std::string &path, CreateFlags flags);

        std::atomic<int> m_count;
        int m_maxCount;
    };
}

namespace Muon
{
    Flags(Kernel::Object::AttributeFlags);
    Flags(Kernel::Object::CreateFlags);
    Flags(Kernel::Object::InternalFlags);
}
