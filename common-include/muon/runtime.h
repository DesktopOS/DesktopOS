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
#include <string>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <elf.h>


namespace Muon
{
    typedef Elf64_Dyn ElfDyn;
    typedef Elf64_Ehdr ElfEhdr;
    typedef Elf64_Phdr ElfPhdr;
    typedef Elf64_Rel ElfRel;
    typedef Elf64_Shdr ElfShdr;
    typedef Elf64_Sym ElfSym;


    class ElfExecutable : public boost::intrusive::list_base_hook<>, private boost::noncopyable
    {
    public:
        ElfExecutable(const void *image);

        void Base(void *base);
        const ElfEhdr *Ehdr();
        void *GetSymbolAddress(const std::string &name);
        const ElfPhdr *Phdr(uint16_t index);
        void Strtab(const char *strtab);
        void Symtab(const ElfSym *symtab, size_t size);

    private:
        void Validate();

        void *m_base;
        static constexpr unsigned char m_class = ELFCLASS64;
        const ElfEhdr *m_ehdr;
        static constexpr uint16_t m_machine = EM_X86_64;
        const char *m_strtab;
        const ElfSym *m_symtab;
        size_t m_symtabsize;
    };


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
