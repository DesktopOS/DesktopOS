/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Muon Kernel Core Component
**********************************************************/
#pragma once

namespace Muon
{
    class Object;

    typedef std::shared_ptr<Object> ObjectRAII;

    class ObjectManager
    {
        friend class Object;

    public:
        typedef void* ValidationToken;
        
        ///
        /// \brief Add an object to an ObjectContainer.
        ///
        /// Places the object into the specified ObjectContainer. ValidatePath must be
        /// called first, and both calls must happen while the ObjectManager GlobalLock
        /// is held.
        ///
        /// \param path     : Full path to object being added.
        /// \param object   : Object to add to the ObjectContainer.
        /// \param token    : Opaque pointer to the ObjectContainer.
        ///
        static void Add(const std::string& path, Object* object, ValidationToken token);

        ///
        /// \brief Retrieve full path to object, including name.
        ///
        /// \param object   : Object to check.
        ///
        /// \return Full path to object.
        ///
        static std::string GetPath(Object* object);

        ///
        /// \brief Initialize the object tree.
        ///
        /// Creates the root directory along with an ObjectContainer to hold it.
        ///
        static void Initialize();

        ///
        /// \brief Retrieve the object from a ValidationToken.
        ///
        /// Given a ValidationToken returned from ValidatePath, where alreadyExists has
        /// been set to true, this function will return the object associated with the
        /// container.
        ///
        /// \param token    : Token returned from ValidatePath.
        ///
        /// \return RAII wrapper around the object.
        ///
        static ObjectRAII OpenFromValidationToken(ValidationToken token);

        ///
        /// \brief Validate that the path will be a valid destination for an object.
        ///
        /// Ensures that every component of the path except for the filename already
        /// exists, and that each component of the path can be opened. Also ensures
        /// that the filename will not collide. The ValidationToken returned may be
        /// used by Add, if alreadyExists is false, or by OpenFromValidationToken if
        /// alreadyExists is true. The GlobalLock must be held.
        ///
        /// \param path         : Full path to validate, including filename.
        /// \param objectExists : Specifies whether or not the object already exists.
        ///
        /// \throw InvalidParameterException    : The specified path is not absolute or
        ///                                       is otherwise invalid.
        /// \throw NotFoundException            : The object was not found.
        ///
        /// \return Opaque pointer used by Add or OpenFromValidationToken.
        ///
        static ValidationToken ValidatePath(const std::string& path,
                                            bool* alreadyExists,
                                            bool* isDirectory);

        static Lock::NonReentrant GlobalLock;

    private:
        class ObjectContainer
        {
            friend class ObjectManager;

        public:
            ///
            /// \brief Construct the container that holds an object and child containers.
            ///
            /// \param object   : Object to hold.
            ///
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

        ///
        /// \brief Virtual destructor to enable derived objects to clean up.
        ///
        virtual ~Object();

        ///
        /// \brief Close a reference to the object.
        ///
        /// If the reference count reaches zero and there is either a deletion in
        /// progress, or the object is not persistent, then it will be removed from
        /// the object namespace at that time. If this function is called when the
        /// reference count is 0, then a kernel panic is initiated.
        ///
        void Close();

        ///
        /// \brief Create or open an existing object.
        ///
        /// Responsible for enforcing CreateObjectMode options, instantiating objects,
        /// and placing them into the object namespace.
        ///
        /// \param path         : Full path to object to open or create.
        /// \param flags        : Flags to pass to the object constructor.
        /// \param createMode   : Whether the object should be created and/or opened.
        ///
        /// \throw AlreadyExistsException       : An object with the same name already
        ///                                       exists.
        /// \throw InvalidParameterException    : The createMode is not valid.
        /// \throw NotADirectoryException       : The parent specified for the object
        ///                                       is not a directory.
        /// \throw NotFoundException            : The object was not found.
        ///
        /// \return RAII wrapper around the object.
        ///
        static ObjectRAII Create(const std::string& name = "",
                                 int flags = 0,
                                 CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        ///
        /// \brief Initiate a deletion of the object.
        ///
        /// The object is not actually deleted until all outstanding references to it
        /// are closed.
        ///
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

        ///
        /// \brief Return the size of the object.
        ///
        /// This function should be overridden by any derived objects that have a
        /// concept of size.
        ///
        /// \return -1 to represent an object that does not support size.
        ///
        virtual long long GetSize();

        ///
        /// \brief Get the type of an object.
        ///
        /// \return ObjectType enumeration representing the object type.
        ///
        ObjectType GetType();

        ///
        /// \brief Determines whether the object is a directory.
        ///
        /// \return true if the object is a directory, false if not.
        ///
        bool IsDirectory();

        ///
        /// \brief Open an object.
        ///
        /// \param path : Path to object.
        ///
        /// \throw NotFoundException    : The object was not found.
        ///
        /// \return RAII wrapper around the object.
        ///
        static ObjectRAII Open(const std::string& path);

        ///
        /// \brief Open an object as the specified type.
        ///
        /// \param path : Path to object.
        ///
        /// \throw IncorrectTypeException   : The object is not of the type specified.
        ///
        /// \return RAII object wrapper of the specified type.
        ///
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

        ///
        /// \brief Reads data from an object.
        ///
        /// If a query handler has been registered for this object, it will be invoked
        /// to perform the operation.
        ///
        /// \param buffer   : Buffer into which data is read.
        /// \param length   : Number of bytes to read.
        /// \param start    : Offset from which to begin reading.
        ///
        /// \return -1 to represent an object that does not support reading data, or
        ///     the result of the Query function if this object has a registered query
        ///     handler.
        ///
        virtual long long Read(char* buffer, long long length, long long start = 0);

        ///
        /// \brief Increment the reference count of the object.
        ///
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

        ///
        /// \brief Sets the query handler for the object.
        ///
        /// \param handler  : Query handler to set.
        ///
        void SetQueryHandler(ObjectRAII handler);

        ///
        /// \brief Wait for the object to become signalled/unblocked.
        ///
        virtual void Wait();

        ///
        /// \brief Wait for the object to be signalled or for the timeout to expire.
        ///
        /// \param time : Maximum time to wait, in milliseconds.
        ///
        /// \throw NotImplementedException  : Always thrown.
        ///
        /// \return true if the object was signalled, false if the timeout expired.
        ///
        bool WaitTimeout(long long time);

        ///
        /// \brief Writes data to an object.
        ///
        /// If a query handler has been registered for this object, it will be invoked
        /// to perform the operation.
        ///
        /// \param buffer   : Data to write.
        /// \param length   : Number of bytes to write, or -1 to write until null terminator.
        /// \param start    : Offset at which to begin writing.
        ///
        /// \return -1 to represent an object that does not support writing data, or
        ///     the result of the Query function if this object has a registered query
        ///     handler.
        ///
        virtual long long Write(const char* buffer, long long length = -1, long long start = 0);

        Object(const Object&) = delete;
        Object& operator=(const Object&) = delete;

    protected:
        ///
        /// \brief Put the object into a blocked/non-signalled state.
        ///
        void Block();

        ///
        /// \brief Signal the object, potentially releasing threads from a wait state.
        ///
        void Signal();

        ///
        /// \brief See if the object is signalled, but do not wait.
        ///
        /// \return true if the object is signalled, false otherwise.
        ///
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
        ObjectRAII m_queryHandler;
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
}