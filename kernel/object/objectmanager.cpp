/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager
*   Muon Kernel Core Component
**********************************************************/
#include <private/object.h>

namespace Muon::Kernel {


Spinlock NamespaceLock;
ObjectContainer *Root;


ObjectContainer *ValidatePath(const std::string &path, bool *alreadyExists, bool *isDirectory)
{
    if (path[0] != '/')
    {
        throw InvalidParameterException();
    }

    ObjectContainer *container = Root;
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
        if (!container->Children.count(component))
        {
            /// \todo Support extended namespaces.
            throw NotFoundException();
        }

        container = container->Children[component];
        position = nextPosition + 1;
    }

    std::string name = path.substr(position);
    if (name.empty())
    {
        throw InvalidParameterException();
    }

    *alreadyExists = container->Children.count(name);
    if (*alreadyExists)
    {
        container = container->Children[name];
    }

    *isDirectory = container->Object->IsDirectory();

    return container;
}
}
