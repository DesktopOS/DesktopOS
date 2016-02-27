/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <map>
#include <string>
#include <internal/kernel.h>
#include <muon/object.h>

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
    extern ObjectContainer *Root;
}
