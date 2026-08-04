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
  Root = Object::create("", Object::CreateFlags::kDirectory | Object::CreateFlags::kPersistent |
                                Object::CreateFlags::kCreateOnly);

  Object::create("/System", Object::CreateFlags::kDirectory | Object::CreateFlags::kPersistent |
                                Object::CreateFlags::kCreateOnly);

  Object::create("/System/Devices", Object::CreateFlags::kDirectory |
                                        Object::CreateFlags::kPersistent |
                                        Object::CreateFlags::kCreateOnly);

  Object::create("/System/Drivers", Object::CreateFlags::kDirectory |
                                        Object::CreateFlags::kPersistent |
                                        Object::CreateFlags::kCreateOnly);
}
} // namespace desktop::kernel::boot
