/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <kernel.h>
#include <object.h>
using namespace Kernel;

Lock::NonReentrant ObjectManager::GlobalLock;
ObjectManager::ObjectContainer* ObjectManager::m_root;


///
/// \brief Open an object.
///
/// \param path : Path to object.
///
/// \throw NotFoundException    : The object was not found.
///
/// \return RAII wrapper around the object.
///
ObjectRAII Kernel::Open(const std::string& path)
{
    Lock lock(ObjectManager::GlobalLock);
    bool alreadyExists, isDirectory;
    auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);

    if (!alreadyExists)
    {
        throw NotFoundException();
    }
    
    return ObjectManager::OpenFromValidationToken(token);
}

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
void ObjectManager::Add(const std::string& path, Object* object, ValidationToken token)
{
    ObjectContainer* container = reinterpret_cast<ObjectContainer*>(token);
    std::string name = path.substr(path.rfind('/') + 1);

    auto newContainer = new ObjectContainer(object, name, container);
    container->m_children[name] = newContainer;
    object->m_container = newContainer;
}

std::string ObjectManager::GetPath(Object* object)
{
    Lock lock(ObjectManager::GlobalLock);
    std::string path;

    for (auto container = object->m_container;
         container && container->m_parent;
         container = container->m_parent)
    {
        path = "/" + container->m_name + path;
    }

    return path;
}

///
/// \brief Initialize the object tree.
///
/// Creates the root directory along with an ObjectContainer to hold it.
///
void ObjectManager::Initialize()
{
    m_root = new ObjectContainer(new Object(CreateObjectFlags::Directory), "", nullptr);
}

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
ObjectRAII ObjectManager::OpenFromValidationToken(ValidationToken token)
{
    ObjectContainer* container = reinterpret_cast<ObjectContainer*>(token);
    return container->m_object->MakeShared();
}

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
ObjectManager::ValidationToken ObjectManager::ValidatePath(const std::string& path,
                                                           bool* alreadyExists,
                                                           bool* isDirectory)
{
    if (path[0] != '/')
    {
        throw InvalidParameterException();
    }

    ObjectContainer* container = ObjectManager::m_root;
    size_t position = 1;
    while (true)
    {
        size_t nextPosition = path.find('/', position);
        if (nextPosition == std::string::npos)
        {
            break;
        }
        else if ((nextPosition - position) == 0)
        {
            throw InvalidParameterException();
        }

        std::string component = path.substr(position, nextPosition - position);
        if (!container->m_children.count(component))
        {
            /// \todo Support extended namespaces.
            throw NotFoundException();
        }

        container = container->m_children[component];
        position = nextPosition + 1;
    }

    std::string name = path.substr(position);
    if (name.empty())
    {
        throw InvalidParameterException();
    }

    *alreadyExists = (container->m_children.count(name) ? true : false);

    if (*alreadyExists)
    {
        container = container->m_children[name];
    }

    *isDirectory = container->m_object->IsDirectory();

    return container;
}


///
/// \brief Construct the container that holds an object and child containers.
///
/// \param object   : Object to hold.
///
ObjectManager::ObjectContainer::ObjectContainer(Object* object,
                                                const std::string& name,
                                                ObjectContainer* parent)
    : m_name(name), m_object(object), m_parent(parent)
{
}