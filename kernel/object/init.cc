/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object manager initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/object.h>

namespace Desktop::Kernel::Boot {

void InitializeObjectManager() {
  Root = Object::Create("", Object::CreateFlags::Directory | Object::CreateFlags::Persistent |
                                Object::CreateFlags::CreateOnly);

  Object::Create("/System", Object::CreateFlags::Directory | Object::CreateFlags::Persistent |
                                Object::CreateFlags::CreateOnly);

  Object::Create("/System/Devices", Object::CreateFlags::Directory |
                                        Object::CreateFlags::Persistent |
                                        Object::CreateFlags::CreateOnly);

  Object::Create("/System/Drivers", Object::CreateFlags::Directory |
                                        Object::CreateFlags::Persistent |
                                        Object::CreateFlags::CreateOnly);
}
} // namespace Desktop::Kernel::Boot
