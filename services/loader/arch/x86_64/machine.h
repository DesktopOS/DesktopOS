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

// Everything about objects that belongs to the instruction set rather than this system: the image's
// machine identification, relocation type meanings, and where thread-local storage sits relative to
// the thread pointer. Only this file names any of it, so an architecture is a directory here and
// dynamic.cpp needs no per-architecture cases.
//
// Named machine.h rather than elf.h because this directory is on the include path, where an elf.h
// would shadow the C library's.
namespace loader {

constexpr Elf64_Half kElfMachine = EM_X86_64;
constexpr const char *kElfMachineName = "x86";

// The relocations the loader applies, by function. This is the only place the numbers appear.
//
// Shared objects built here contain the first five in quantity and the thread-local pair
// occasionally; compilers emit the descriptor form instead of that pair only when asked, which this
// build does not do on this architecture.
constexpr uint32_t kRelocationRelative = R_X86_64_RELATIVE;
constexpr uint32_t kRelocationAbsolute = R_X86_64_64;
constexpr uint32_t kRelocationGlobalData = R_X86_64_GLOB_DAT;
constexpr uint32_t kRelocationJumpSlot = R_X86_64_JUMP_SLOT;
constexpr uint32_t kRelocationCopy = R_X86_64_COPY;
constexpr uint32_t kRelocationTlsModule = R_X86_64_DTPMOD64;
constexpr uint32_t kRelocationTlsOffset = R_X86_64_DTPOFF64;
constexpr uint32_t kRelocationTlsPointer = R_X86_64_TPOFF64;
constexpr uint32_t kRelocationTlsDescriptor = R_X86_64_TLSDESC;

// Variant II thread-local storage: blocks sit below the thread pointer with the control block at
// it, so offsets are negative and the first block ends at the thread pointer.
constexpr bool kTlsAboveThreadPointer = false;

// The space the architecture reserves at the thread pointer before the first block. Variant II
// reserves none, since the control block is on the other side.
constexpr uint64_t kTlsReserved = 0;
} // namespace loader
