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

constexpr Elf64_Half kElfMachine = EM_AARCH64;
constexpr const char *kElfMachineName = "AArch64";

// The relocations the loader applies, by what they do. The names on the right are the only place
// the numbers appear.
//
// A shared object built here carries four of these in quantity and the descriptor form in ones and
// twos. The pair below it -- a module and an offset into that module's block, resolved through the
// thread's vector -- is the older way of saying the same thing, and nothing here emits it: this
// compiler has no -mtls-dialect for AArch64 and descriptors are what it produces.
constexpr uint32_t kRelocationRelative = R_AARCH64_RELATIVE;
constexpr uint32_t kRelocationAbsolute = R_AARCH64_ABS64;
constexpr uint32_t kRelocationGlobalData = R_AARCH64_GLOB_DAT;
constexpr uint32_t kRelocationJumpSlot = R_AARCH64_JUMP_SLOT;
constexpr uint32_t kRelocationCopy = R_AARCH64_COPY;
constexpr uint32_t kRelocationTlsModule = R_AARCH64_TLS_DTPMOD;
constexpr uint32_t kRelocationTlsOffset = R_AARCH64_TLS_DTPREL;
constexpr uint32_t kRelocationTlsPointer = R_AARCH64_TLS_TPREL;
constexpr uint32_t kRelocationTlsDescriptor = R_AARCH64_TLSDESC;

// Thread-local storage is variant I here: the blocks sit above the thread pointer and the thread
// control block below it, so an offset from the thread pointer is positive and the first block
// assigned is the one nearest it.
constexpr bool kTlsAboveThreadPointer = true;

// How much room the architecture reserves at the thread pointer before the first block. The two
// words here are what mlibc calls TP_TCB_OFFSET, and the same sixteen bytes are why the control
// block is described as ending past the thread pointer rather than at it.
constexpr uint64_t kTlsReserved = 16;
} // namespace loader
