/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <exceptions.h>
#include <kernel.h>
#include <map>

namespace Kernel
{
    class Object;
    using namespace Desktop;

    typedef std::shared_ptr<Object> ObjectRAII;

    class Object : private Uncopyable
    {
        friend class ObjectManager;
        
    public:
        enum class QueryType
        {
            Open,
            GetNextChild,
            Read,
            Write,
            Truncate
        };

        ///
        /// \brief Initialize the object.
        ///
        /// \param flags    : Object initialization flags.
        ///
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
        virtual void Wait();
        bool WaitTimeout(long long time);
        virtual long long Write(const char* buffer, long long length = -1, long long start = 0);

    protected:
        void Block();
        void Signal();
        virtual bool TryWait();

        int m_blockCount;

    private:
        enum Flags
        {
            DeletionInProgress = 1,
            Directory = 2,
            Temporary = 4
        };

        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        ObjectRAII MakeShared();

        int m_flags;
        std::string m_name;
        Object* m_queryHandler;
        int m_refCount;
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

    ObjectRAII Open(const std::string& path);

    template<typename T> std::shared_ptr<T> Open(const std::string& path)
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
}