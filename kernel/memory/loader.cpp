/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel module loader
*   Muon Kernel Core Component
**********************************************************/
#include <internal/memory.h>

namespace Muon::Kernel {

char *KernelStrtab;
ElfSym *KernelSymtab;
size_t KernelSymtabSize;
}
