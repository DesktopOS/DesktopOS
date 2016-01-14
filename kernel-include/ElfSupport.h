/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   ELF structures
*   Muon Kernel Core Component
**********************************************************/
#pragma once

namespace Kernel
{
    typedef Elf64_Dyn ElfDyn;
    typedef Elf64_Ehdr ElfEhdr;
    typedef Elf64_Rel ElfRel;
    typedef Elf64_Shdr ElfShdr;
    typedef Elf64_Sym ElfSym;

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
    };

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
        void ProcessRelocations(unsigned type);

        enum class Type
        {
            Driver,
            Library,
            Program
        };

        void* base;
        void (*entry)();
        char* image;
        ElfRel* jmpRel;
        std::string name;
        void* pltGot;
        unsigned pltRel;
        unsigned pltRelSz;
        ElfRel* rel;
        unsigned relEnt;
        unsigned relSz;
        unsigned strSz;
        char* strTab;
        unsigned symEnt;
        ElfSym* symTab;
        unsigned symTabSz;
        Type type;
    };
}