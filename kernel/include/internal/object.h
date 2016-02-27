/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <map>
#include <string>
#include <muon/object.h>
#include <muon/sync.h>


namespace Muon::Kernel
{
    struct ObjectContainer
    {
        std::map<std::string, ObjectContainer *> Children;
        std::string Name;
        Object *Object;
        ObjectContainer *Parent;
    };

    ObjectContainer *ValidatePath(const std::string &path, bool *alreadyExists, bool *isDirectory);

    extern Spinlock NamespaceLock;
}
