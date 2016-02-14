/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Runtime library
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cassert>
#include <cstddef>
#include <elf.h>

namespace Muon
{
    typedef Elf64_Dyn ElfDyn;
    typedef Elf64_Ehdr ElfEhdr;
    typedef Elf64_Phdr ElfPhdr;
    typedef Elf64_Rel ElfRel;
    typedef Elf64_Shdr ElfShdr;
    typedef Elf64_Sym ElfSym;

    template <typename T, size_t N>
    constexpr size_t countof(T(&)[N])
    {
        return N;
    }

    template <class T> T AddPtr(T ptr, size_t offset)
    {
        return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
    }

    template <typename T, std::size_t N> constexpr std::size_t countof(T const (&)[N])
    {
        return N;
    }

    template <class T> bool IsPowerOf2(T value)
    {
        return value && !(value & (value - 1));
    }

    template <class T> T AlignDown(T value, unsigned alignment)
    {
        assert(IsPowerOf2(alignment));
        return value & ~(alignment - 1);
    }

    template <class T> T AlignUp(T value, unsigned alignment)
    {
        assert(IsPowerOf2(alignment));
        return (value + alignment - 1) & -alignment;
    }
}
