/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object format, per architecture
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <elf.h>
#include <stdint.h>

// Everything about an object that is the instruction set's rather than this system's: what an image
// says it is, which relocation type means what, and where a thread's local storage sits relative to
// the thread pointer. This is the only file that names any of it, so an architecture is a directory
// here and no switch in dynamic.cpp grows a case.
//
// Named machine.h rather than elf.h because this directory goes on the include path: a header
// called elf.h here would shadow the C library's for everything compiled after it.
namespace loader {

constexpr Elf64_Half kElfMachine = EM_X86_64;
constexpr const char *kElfMachineName = "x86";

// The relocations the loader applies, by what they do. The names on the right are the only place
// the numbers appear.
//
// A shared object built here carries five of these in quantity and the thread-local pair in ones
// and twos; the descriptor form is what a compiler emits instead of that pair when it is asked to,
// which this one is not on this architecture.
constexpr uint32_t kRelocationRelative = R_X86_64_RELATIVE;
constexpr uint32_t kRelocationAbsolute = R_X86_64_64;
constexpr uint32_t kRelocationGlobalData = R_X86_64_GLOB_DAT;
constexpr uint32_t kRelocationJumpSlot = R_X86_64_JUMP_SLOT;
constexpr uint32_t kRelocationCopy = R_X86_64_COPY;
constexpr uint32_t kRelocationTlsModule = R_X86_64_DTPMOD64;
constexpr uint32_t kRelocationTlsOffset = R_X86_64_DTPOFF64;
constexpr uint32_t kRelocationTlsPointer = R_X86_64_TPOFF64;
constexpr uint32_t kRelocationTlsDescriptor = R_X86_64_TLSDESC;

// Thread-local storage is variant II here: the blocks sit below the thread pointer and the thread
// control block sits at it, so an offset from the thread pointer is negative and the first block
// assigned is the one that ends at it.
constexpr bool kTlsAboveThreadPointer = false;

// How much room the architecture reserves at the thread pointer before the first block. Variant II
// reserves none, the control block being on the other side of it.
constexpr uint64_t kTlsReserved = 0;
} // namespace loader
