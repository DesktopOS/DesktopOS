/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
namespace desktop::loader {

constexpr Elf64_Half kElfMachine = EM_AARCH64;
constexpr const char *kElfMachineName = "AArch64";

// The relocations the loader applies, by function. This is the only place the numbers appear.
//
// Shared objects built here contain the first four in quantity and the descriptor form
// occasionally. The module-and-offset pair below is the older equivalent, resolved through the
// thread's vector; nothing here emits it, since this compiler has no -mtls-dialect for AArch64 and
// produces descriptors.
constexpr uint32_t kRelocationRelative = R_AARCH64_RELATIVE;
constexpr uint32_t kRelocationAbsolute = R_AARCH64_ABS64;
constexpr uint32_t kRelocationGlobalData = R_AARCH64_GLOB_DAT;
constexpr uint32_t kRelocationJumpSlot = R_AARCH64_JUMP_SLOT;
constexpr uint32_t kRelocationCopy = R_AARCH64_COPY;
constexpr uint32_t kRelocationTlsModule = R_AARCH64_TLS_DTPMOD;
constexpr uint32_t kRelocationTlsOffset = R_AARCH64_TLS_DTPREL;
constexpr uint32_t kRelocationTlsPointer = R_AARCH64_TLS_TPREL;
constexpr uint32_t kRelocationTlsDescriptor = R_AARCH64_TLSDESC;

// Variant I thread-local storage: blocks sit above the thread pointer with the control block below,
// so offsets are positive and the first block is nearest the thread pointer.
constexpr bool kTlsAboveThreadPointer = true;

// The space the architecture reserves at the thread pointer before the first block: two words,
// which mlibc calls TP_TCB_OFFSET, and why the control block is described as ending past the thread
// pointer rather than at it.
constexpr uint64_t kTlsReserved = 16;
} // namespace desktop::loader
