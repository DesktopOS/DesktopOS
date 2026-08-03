/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Runtime library (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

#include <algorithm>
#include <desktop/debug.h>
#include <desktop/runtime.h>
#include <desktop/types.h>
#include <internal/memory.h>

//
// These four came from musl's x86_64/reloc.h, which was part of its dynamic
// linker rather than of any standard header, and went with it. They are just
// architecture-neutral spellings of the x86_64 relocation types, used by the
// switch in runtime/ElfExecutable.cpp; <elf.h> supplies the R_X86_64_ values
// they map onto.
//
#define REL_SYMBOLIC R_X86_64_64
#define REL_GOT R_X86_64_GLOB_DAT
#define REL_PLT R_X86_64_JUMP_SLOT
#define REL_RELATIVE R_X86_64_RELATIVE
