/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object manager initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/object.h>

namespace desktop::kernel::boot {

void initializeObjectManager() {
  Root = Object::create("", Object::CreateFlags::Directory | Object::CreateFlags::Persistent |
                                Object::CreateFlags::CreateOnly);

  Object::create("/System", Object::CreateFlags::Directory | Object::CreateFlags::Persistent |
                                Object::CreateFlags::CreateOnly);

  Object::create("/System/Devices", Object::CreateFlags::Directory |
                                        Object::CreateFlags::Persistent |
                                        Object::CreateFlags::CreateOnly);

  Object::create("/System/Drivers", Object::CreateFlags::Directory |
                                        Object::CreateFlags::Persistent |
                                        Object::CreateFlags::CreateOnly);
}
} // namespace desktop::kernel::boot
