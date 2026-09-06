/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot command line
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <string.h>

// See kernel/include/kernel/commandline.h and library/commandline.md.
namespace desktop::kernel {
namespace {

// What a person types, and no more. The line is a handful of words asking for a log level or a
// trace category, and a machine whose operator wants more than this wants a configuration file.
constexpr size_t kCapacity = 512;

// In .bss rather than on any heap, because this is filled during machine startup: on the PC before
// the memory map has been read, and on a devicetree board before the blob it is read out of stops
// being reachable.
char Line[kCapacity];
} // namespace

const char *commandLine() { return Line; }

void setCommandLine(const char *text, size_t bound) {
  if (!text) {
    return;
  }

  size_t length = 0;
  while ((length < bound) && (length < kCapacity - 1) && text[length]) {
    ++length;
  }

  memcpy(Line, text, length);
  Line[length] = '\0';

  DbgPrintf("Command line: %s", Line);
}
} // namespace desktop::kernel
