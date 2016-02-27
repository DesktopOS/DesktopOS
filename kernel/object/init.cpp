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
    Root = new ObjectContainer();
    Root->Object = new Object(CreateObjectFlags::Directory);
    Object::Create("/System", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Devices", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Drivers", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Processes", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
}
}
