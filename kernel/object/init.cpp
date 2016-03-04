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
    Root = Object::Create("", CreateObjectFlags::Directory | CreateObjectFlags::Persistent, CreateObjectMode::CreateOnly);
    Object::Create("/System", CreateObjectFlags::Directory | CreateObjectFlags::Persistent, CreateObjectMode::CreateOnly);
    Object::Create("/System/Devices", CreateObjectFlags::Directory | CreateObjectFlags::Persistent, CreateObjectMode::CreateOnly);
    Object::Create("/System/Drivers", CreateObjectFlags::Directory | CreateObjectFlags::Persistent, CreateObjectMode::CreateOnly);
    Object::Create("/System/Processes", CreateObjectFlags::Directory | CreateObjectFlags::Persistent, CreateObjectMode::CreateOnly);
}
}
