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

    class ObjectManager
    {
        friend class Object;

    public:
        typedef void* ValidationToken;
        
        static void Add(const std::string& path, Object* object, ValidationToken token);
        static std::string GetPath(Object* object);
        static void Initialize();
        static ObjectRAII OpenFromValidationToken(ValidationToken token);

        static ValidationToken ValidatePath(
            const std::string& path,
            bool* alreadyExists,
            bool* isDirectory);

        static Lock::NonReentrant GlobalLock;

    private:
        class ObjectContainer
        {
            friend class ObjectManager;

        public:
            ObjectContainer(Object* object, const std::string& name, ObjectContainer* parent);

        private:
            std::map<std::string, ObjectContainer*> m_children;
            std::string m_name;
            Object* m_object;
            ObjectContainer* m_parent;
        };

        static ObjectContainer* m_root;
    };

    class Object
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
        explicit Object(int flags);

        virtual ~Object();

        void Close();

        static ObjectRAII Create(const std::string& name = "",
                                 int flags = 0,
                                 CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        void Delete();

        ///
        /// \brief Retrieve the value of the specified attribute.
        ///
        /// \param name : Name of attribute.
        ///
        /// \throw IncorrectTypeException   : Always thrown.
        ///
        template<typename T> T GetAttribute(const std::string& name)
        {
            throw IncorrectTypeException();
        }

        std::string GetPath();
        virtual long long GetSize();
        ObjectType GetType();
        bool IsDirectory();

        ///
        /// \brief Handle a redirected operation.
        ///
        /// This function should be overridden by any derived objects that can handle the query
        /// interface.
        ///
        /// \param object   : Object on which to operate.
        /// \param type     : Operation to perform.
        /// \param buffer   : Operation-specific data.
        /// \param length   : Number of bytes to read or write.
        /// \param start    : Offset at which to begin reading or writing.
        ///
        /// \throw  NotImplementedException : Always thrown.
        ///
        virtual long long Query(void* object,
                                QueryType type,
                                void* buffer,
                                long long length,
                                long long start);

        virtual long long Read(char* buffer, long long length, long long start = 0);
        void Reference();

        ///
        /// \brief Set an attribute to the specified value.
        ///
        /// \param name     : Name of attribute.
        /// \param value    : Value to store.
        ///
        void SetAttribute(const std::string& name, long long value);

        ///
        /// \brief Set an attribute to the specified value.
        ///
        /// \param name     : Name of attribute.
        /// \param value    : Value to store.
        ///
        void SetAttribute(const std::string& name, const std::string& value);

        virtual void Wait();
        bool WaitTimeout(long long time);
        virtual long long Write(const char* buffer, long long length = -1, long long start = 0);

        Object(const Object&) = delete;
        Object& operator=(const Object&) = delete;

    protected:
        void Block();
        void Signal();
        virtual bool TryWait();

        std::atomic<int> m_blockCount;
        int m_flags;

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

        ObjectManager::ObjectContainer* m_container;
        std::map<std::string, long long> m_intAttributes;
        Lock::Standard m_lock;
        Object* m_queryHandler;
        std::atomic<int> m_refCount;
        std::map<std::string, std::string> m_stringAttributes;
    };

    ///
    /// \brief Retrieve specified integer attribute.
    ///
    /// \param name : Name of attribute.
    ///
    /// \throw IncorrectTypeException   : The attribute exists, but is not an integer.
    /// \throw NotFoundException        : The attribute was not found.
    ///
    /// \return Attribute value.
    ///
    template<> long long Object::GetAttribute<long long>(const std::string& name);

    ///
    /// \brief Retrieve specified string attribute.
    ///
    /// \param name : Name of attribute.
    ///
    /// \throw IncorrectTypeException   : The attribute exists, but is not a string.
    /// \throw NotFoundException        : The attribute was not found.
    ///
    /// \return Attribute value.
    ///
    template<> std::string Object::GetAttribute<std::string>(const std::string& name);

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