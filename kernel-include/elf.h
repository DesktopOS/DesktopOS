/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   ELF structures
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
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
            DT_REL = 17,
            DT_RELSZ = 18,
            DT_JMPREL = 23
        };

        Type type;
        unsigned ptr;
    } PackedStruct;

    struct ElfHeader
    {
        unsigned char magic[4];
        unsigned char bitness;
        unsigned char endian;
        unsigned char ver_1;
        unsigned char res[9];
        unsigned short file_type;
        unsigned short machine;
        unsigned ver_2;
        void (*entry)();
        unsigned phtab_offset;
        unsigned shtab_offset;
        unsigned flags;
        unsigned short file_hdr_size;
        unsigned short phtab_ent_size;
        unsigned short num_phs;
        unsigned short shtab_ent_size;
        unsigned short num_shs;
        unsigned short shstrtab_index;
    } PackedStruct;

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

        Type GetType();

        unsigned offset;
        unsigned info;
    } PackedStruct;

    struct ElfSection
    {
        enum class Type : unsigned
        {
            SHT_SYMTAB = 2,
            SHT_STRTAB = 3
        };

        unsigned name;
        Type type;
        unsigned flags;
        unsigned addr;
        unsigned offset;
        unsigned size;
        unsigned link;
        unsigned info;
        unsigned addralign;
        unsigned entsize;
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

    struct ElfSymbol
    {
        enum class BindingType
        {
            STB_LOCAL = 0,
            STB_GLOBAL = 1,
            STB_WEAK = 2,
            STB_LOPROC = 13,
            STB_HIPROC = 15
        };

        BindingType GetBinding();

        unsigned name;
        unsigned value;
        unsigned size;
        unsigned char info;
        unsigned char other;
        unsigned short index;
    } PackedStruct;

    class ElfInfo
    {
    public:
        ElfInfo();
        bool operator==(const std::string& rhs);
        bool operator==(const ElfInfo& rei);
        bool operator==(unsigned rhs);

        enum class Type
        {
            Driver,
            Library,
            Program
        };

        char* base;
        void (*entry)();
        unsigned* got;
        char* image;
        ElfRelocation* jumpRelocation;
        std::string name;
        unsigned number;
        unsigned pltRelocationSize;
        ElfRelocation* relocation;
        unsigned relocationSize;
        void* resolve;
        char* string;
        char* symbol;
        Type type;
    };
}