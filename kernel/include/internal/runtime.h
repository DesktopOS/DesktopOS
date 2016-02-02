/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Runtime library
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstddef>
#include <elf.h>

namespace Muon
{
    typedef Elf64_Dyn ElfDyn;
    typedef Elf64_Ehdr ElfEhdr;
    typedef Elf64_Rel ElfRel;
    typedef Elf64_Shdr ElfShdr;
    typedef Elf64_Sym ElfSym;

    template <class T> T AddPtr(T ptr, size_t offset)
    {
        return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
    }
}
