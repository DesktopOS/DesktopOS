/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   ELF structures
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <arch.h>
#include <kernel.h>
#include <string>

namespace Kernel
{
    struct ElfDynamic
    {
        enum class Type : unsigned
        {
            DT_NULL = 0,
            DT_NEEDED = 1,
            DT_PLTRELSZ = 2,
            DT_PLTGOT = 3,
            DT_STRTAB = 5,
            DT_SYMTAB = 6,
            DT_RELA = 7,
            DT_RELASZ = 8,
            DT_RELAENT = 9,
            DT_STRSZ = 10,
            DT_SYMENT = 11,
            DT_REL = 17,
            DT_RELSZ = 18,
            DT_RELENT = 19,
            DT_PLTREL = 20,
            DT_JMPREL = 23
        };

        Type type;
        unsigned ptr;
    } PackedStruct;

    struct ElfInfo;
    struct ElfHeader
    {
        ///
        /// \brief Retrieve the native EI_CLASS.
        ///
        /// \return Native EI_CLASS.
        ///
        unsigned char NativeClass();

        ///
        /// \brief Retrieve the native e_machine type.
        ///
        /// \return Native e_machine type.
        ///
        unsigned short NativeMachine();

        ///
        /// \brief Validate the ELF header.
        ///
        /// Ensure that the ELF header is valid, and is not an unsupported architecture, version, or
        /// architecture.
        ///
        /// \param elfInfo  : Information about the ELF module.
        ///
        /// \throw InvalidFormatException   : The ELF header failed validation.
        ///
        void Validate(ElfInfo& elfInfo);

        static const int EI_MAG_0 = 0;
        static const int EI_MAG_1 = 1;
        static const int EI_MAG_2 = 2;
        static const int EI_MAG_3 = 3;
        static const int EI_CLASS = 4;
        static const int EI_DATA = 5;
        static const int EI_VERSION = 6;
        static const int EI_PAD = 7;
        static const int EI_NIDENT = 16;
        static const unsigned char ELFCLASSNONE = 0;
        static const unsigned char ELFCLASS32 = 1;
        static const unsigned char ELFCLASS64 = 2;
        static const unsigned char ELFDATANONE = 0;
        static const unsigned char ELFDATA2LSB = 1;
        static const unsigned char ELFDATA2MSB = 2;
        static const unsigned char ELFMAG0 = 0x7f;
        static const unsigned char ELFMAG1 = 'E';
        static const unsigned char ELFMAG2 = 'L';
        static const unsigned char ELFMAG3 = 'F';
        static const unsigned short EM_M32 = 1;
        static const unsigned short EM_SPARC = 2;
        static const unsigned short EM_386 = 3;
        static const unsigned short EM_68K = 4;
        static const unsigned short EM_88K = 5;
        static const unsigned short EM_860 = 7;
        static const unsigned short EM_MIPS = 8;
        static const unsigned short EM_MIPS_RS4_BE = 10;
        static const unsigned short EM_X86_64 = 62;
        static const unsigned short ET_NONE = 0;
        static const unsigned short ET_REL = 1;
        static const unsigned short ET_EXEC = 2;
        static const unsigned short ET_DYN = 3;
        static const unsigned short ET_CORE = 4;
        static const unsigned short ET_LOPROC = 0xff00;
        static const unsigned short ET_HIPROC = 0xffff;
        static const unsigned char EV_NONE = 0;
        static const unsigned char EV_CURRENT = 1;

        unsigned char e_ident[EI_NIDENT];
        unsigned short e_type;
        unsigned short e_machine;
        unsigned e_version;
        void (*e_entry)();
        unsigned e_phoff;
        unsigned e_shoff;
        unsigned e_flags;
        unsigned short e_ehsize;
        unsigned short e_phentsize;
        unsigned short e_phnum;
        unsigned short e_shentsize;
        unsigned short e_shnum;
        unsigned short e_shstrndx;
    } PackedStruct;

    struct ElfSymbol;
    struct ElfRelocation
    {
        enum class Type
        {
            R_386_NONE = 0,
            R_386_32 = 1,
            R_386_PC32 = 2,
            R_386_GOT32 = 3,
            R_386_PLT32 = 4,
            R_386_COPY = 5,
            R_386_GLOB_DAT = 6,
            R_386_JMP_SLOT = 7,
            R_386_RELATIVE = 8,
            R_386_GOTOFF = 9,
            R_386_GOTPC = 10
        };

        ///
        /// \brief Retrieve symbol information for the relocation.
        ///
        /// \return Symbol information.
        ///
        ElfSymbol* GetSymbol(ElfInfo* elfInfo);

        ///
        /// \brief Retrieve relocation type.
        ///
        /// \return Relocation type.
        ///
        Type GetType();

        unsigned offset;
        unsigned info;
    } PackedStruct;

    struct ElfSection
    {
        enum class Type : unsigned
        {
            SHT_SYMTAB = 2,
            SHT_STRTAB = 3,
            SHT_DYNSYM = 11
        };

        unsigned name;
        Type type;
        size_t flags;
        void* addr;
        size_t offset;
        size_t size;
        unsigned link;
        unsigned info;
        size_t addralign;
        size_t entsize;
    } PackedStruct;

    struct ElfSegment
    {
        enum class Type : unsigned
        {
            PT_NULL = 0,
            PT_LOAD = 1,
            PT_DYNAMIC = 2,
            PT_INTERP = 3,
            PT_NOTE = 4,
            PT_SHLIB = 5,
            PT_PHDR = 6,
            PT_LOPROC = 0x70000000,
            PT_HIPROC = 0x7fffffff
        };

        Type type;
        unsigned offset;
        unsigned virt_adr;
        unsigned phys_adr;
        unsigned disk_size;
        unsigned mem_size;
        unsigned flags;
        unsigned align;
    } PackedStruct;

    struct ElfInfo
    {
        ///
        /// \brief Initialize ElfInfo structure.
        ///
        ElfInfo();

        /**
         * Retrieve the address of a named symbol.
         *
         * @param name  Name of symbol.
         *
         * @return Virtual address of symbol, or nullptr if the symbol does not exist.
         */
        void* GetSymbolAddress(const std::string& name);

        ///
        /// \brief Parse the dynamic segment and perform validation.
        ///
        /// \param offset   : Offset into file where the dynamic segment starts.
        ///
        /// \throw InvalidFormatException   : The dynamic segment failed validation.
        /// \throw NotImplementedException  : A DT_RELA relocation was encountered.
        ///
        void InitializeDynamicSegment(unsigned offset);

        ///
        /// \brief Perform relocation fix-ups.
        ///
        /// Performs all relocation fix-ups for the specified relocation type.
        /// InitializeDynamicSegment must be called first.
        ///
        /// \param type : Relocation type to process.
        ///
        void ProcessRelocations(ElfDynamic::Type type);

        enum class Type
        {
            Driver,
            Library,
            Program
        };

        void* base;
        void (*entry)();
        char* image;
        ElfRelocation* jmpRel;
        std::string name;
        void* pltGot;
        ElfDynamic::Type pltRel;
        unsigned pltRelSz;
        ElfRelocation* rel;
        unsigned relEnt;
        unsigned relSz;
        unsigned strSz;
        char* strTab;
        unsigned symEnt;
        ElfSymbol* symTab;
        unsigned symTabSz;
        Type type;
    };
}