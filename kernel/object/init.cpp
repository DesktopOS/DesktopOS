/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager initialization
*   Muon Kernel Core Component
**********************************************************/
#include <private/object.h>

namespace Muon::Kernel::Boot {

void InitializeObjectManager()
{
    Root = Object::Create(
               "",
               Object::CreateFlags::Directory | Object::CreateFlags::Persistent | Object::CreateFlags::CreateOnly);

    Object::Create(
        "/System",
        Object::CreateFlags::Directory | Object::CreateFlags::Persistent | Object::CreateFlags::CreateOnly);

    Object::Create(
        "/System/Devices",
        Object::CreateFlags::Directory | Object::CreateFlags::Persistent | Object::CreateFlags::CreateOnly);

    Object::Create(
        "/System/Drivers",
        Object::CreateFlags::Directory | Object::CreateFlags::Persistent | Object::CreateFlags::CreateOnly);
}
}
