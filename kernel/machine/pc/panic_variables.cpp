/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A panic's text in firmware variables
 *   Desktop Kernel Core Component
 **********************************************************/
#include "panic_variables.h"
#include "runtime_services.h"

#include <cstdint>
#include <kernel/debug.h>
#include <kernel/processor.h>
#include <machine/boot_info.h>

// A machine whose memory does not survive a reset has nothing in its kept log afterwards, and one
// whose display a driver has taken shows nothing a panic draws. On the EliteBook 745 G6 both are
// true, which left only the panic record. So a panic, once it has stopped the other processors and
// written that record, also writes the end of the log, which its report ends, into firmware
// variables through the runtime services' SetVariable. The next boot's loader reads them back and
// deletes them. See kernel/watchdog.md#the-panics-text.
//
// The panic calls the firmware through runtime_services.cpp's tables, on a stack of its own, since
// the one it panicked on may have little left.
namespace desktop::kernel::panicvariables {
namespace {

using boot::kPanicChunkBytes;
using boot::kPanicChunks;

using runtimeservices::Guid;

// The loader's vendor GUID, kDesktopVariables in efi/efi.h, which the PE build has to itself.
constexpr Guid kDesktopVariables{
    0x6a3f5e2c, 0x9b1d, 0x4f0e, {0x8c, 0x47, 0x2d, 0x5e, 0x91, 0xa0, 0x3b, 0x7c}};

const runtimeservices::Services *Firmware;

// Statics, since a panic allocates nothing. Linux calls the runtime services on a kernel stack of
// 16 KB as well.
char Chunk[kPanicChunkBytes];
alignas(16) uint8_t Stack[16 * 1024];

// Chunk 00 is the newest text, so a variable store that fills part way keeps the panic's report.
[[noreturn]] void writeChunks() {
  // The firmware may use SSE. The kernel saves that state eagerly, so this is only in case.
  asm volatile("clts");

  for (unsigned index = 0; index < kPanicChunks; ++index) {
    auto size = debugRingTail(Chunk, sizeof(Chunk), index * kPanicChunkBytes);
    if (!size) {
      break;
    }

    char16_t name[] = u"DesktopPanic00";
    name[12] = static_cast<char16_t>(u'0' + index / 10);
    name[13] = static_cast<char16_t>(u'0' + index % 10);
    if (Firmware->setVariable(name, &kDesktopVariables, runtimeservices::kNonVolatile, size,
                              Chunk)) {
      break;
    }
  }

  // The panic's own stack is left behind, so it ends here.
  finishPanic();
}
} // namespace

void save() {
  Firmware = runtimeservices::loadForPanic();
  if (!Firmware) {
    return;
  }

  asm volatile("mov %0, %%rsp\n\t"
               "call *%1\n\t"
               "ud2" ::"r"(Stack + sizeof(Stack)),
               "r"(&writeChunks)
               : "memory");
  __builtin_unreachable();
}
} // namespace desktop::kernel::panicvariables
