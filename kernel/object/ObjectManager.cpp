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

void ObjectManager::Initialize()
{
    m_root = new ObjectContainer(new Object(CreateObjectFlags::Directory), "", nullptr);
}

ObjectRAII ObjectManager::OpenFromValidationToken(ValidationToken token)
{
    ObjectContainer* container = reinterpret_cast<ObjectContainer*>(token);
    return container->m_object->MakeShared();
}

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


ObjectManager::ObjectContainer::ObjectContainer(Object* object,
                                                const std::string& name,
                                                ObjectContainer* parent)
    : m_name(name), m_object(object), m_parent(parent)
{
}