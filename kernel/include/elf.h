/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* ELF Structures
* Desktop Core Component
****************************************/

#ifndef _ELF_H_KERNEL
#define _ELF_H_KERNEL

#include <string>

namespace Kernel
{
	struct ElfDynamic
	{
		unsigned type;
		unsigned ptr;
	};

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
	};

	struct ElfRelocation
	{
		unsigned offset;
		unsigned info;
	};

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
	};

	struct ElfSegment
	{
		unsigned type;
		unsigned offset;
		unsigned virt_adr;
		unsigned phys_adr;
		unsigned disk_size;
		unsigned mem_size;
		unsigned flags;
		unsigned align;
	};

	struct ElfSymbol
	{
		unsigned name;
		unsigned value;
		unsigned size;
		unsigned char info;
		unsigned char other;
		unsigned short index;
	};

	class ElfInfo
	{
	public:
		ElfInfo();
		bool operator==(const std::string& rhs);
		bool operator==(const ElfInfo& rei);
		bool operator== (unsigned rhs);

		enum Type
		{
			EXECUTABLE = 0,
			LIBRARY = 1,
			DRIVER = 2
		};

		unsigned base;
		void (*entry)();
		unsigned* got;
		char* image;
		char* jumpRelocation;
		std::string name;
		unsigned number;
		unsigned pltRelocationSize;
		char* relocation;
		unsigned relocationSize;
		void* resolve;
		char* string;
		char* symbol;
		Type type;
	};

	void LoadExecutable(const std::string& name);
	void ParseElf(ElfInfo* elfInfo, int flags=0);
}

#endif
