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
#include <link.h>


namespace Muon
{
    class ElfExecutable : public boost::intrusive::list_base_hook<>, private boost::noncopyable
    {
    public:
        ElfExecutable(const char *name, const void *image, ElfExecutable *library = nullptr);

        void *Base() const;
        void Base(void *base);
        const ElfW(Ehdr) *Ehdr() const;
        void *GetSymbolAddress(const std::string &name) const;
        void InitializeModule();
        const char *Name() const;
        const ElfW(Phdr) *Phdr(ElfW(Half) index) const;
        void ProcessDynamic();
        void ProcessRelocations();
        void UninitializeModule();

    private:
        typedef void(*InitFini)();
        void ProcessRelocation(const ElfW(Rel) *rel, ElfW(Addr) type);
        void Validate();

        void *m_base;
        static constexpr unsigned char m_class = ELFCLASS64;
        const ElfW(Ehdr) *m_ehdr;
        InitFini m_fini;
        InitFini *m_finiArray;
        ElfW(Addr) m_finiArraySize;
        const uint32_t *m_hash;
        InitFini m_init;
        InitFini *m_initArray;
        ElfW(Addr) m_initArraySize;
        const ElfW(Rel) *m_jmprel;
        const ElfExecutable *m_library;
        static constexpr ElfW(Half) m_machine = EM_X86_64;
        const char *m_name;
        uintptr_t *m_pltgot;
        ElfW(Addr) m_pltrel;
        ElfW(Addr) m_pltrelSize;
        const ElfW(Rel) *m_rel;
        const ElfW(Rela) *m_rela;
        ElfW(Addr) m_relaEnt;
        ElfW(Addr) m_relaSize;
        ElfW(Addr) m_relEnt;
        ElfW(Addr) m_relSize;
        const char *m_strtab;
        ElfW(Addr) m_strtabSize;
        ElfW(Addr) m_symEnt;
        const ElfW(Sym) *m_symtab;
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
