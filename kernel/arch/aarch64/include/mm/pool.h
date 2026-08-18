#pragma once

#include <mm/types.h>

namespace desktop::kernel::mm {

void *mapIoSpace(physaddr_t physical, size_t size, Permission perm, Cache cache);
void mapPage(void *address, physaddr_t physical, Permission perm, Cache cache);
void reservePte(void *address);

} // namespace desktop::kernel::mm