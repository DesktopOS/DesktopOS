/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Enough for a typed command line: a few words selecting a log level or trace category. More than
// this calls for a configuration file.
constexpr size_t kCapacity = 512;

// In .bss rather than the heap, since it is filled during machine startup: on the PC before the
// memory map is read, and on a devicetree board before the blob becomes unreachable.
char Line[kCapacity];
} // namespace

const char *commandLine() { return Line; }

uint64_t commandLineNumber(const char *key, uint64_t fallback) {
  auto keyLength = strlen(key);

  for (const char *word = Line; *word;) {
    while ((*word == ' ') || (*word == '\t')) {
      ++word;
    }

    if (!*word) {
      break;
    }

    const char *end = word;
    while (*end && (*end != ' ') && (*end != '\t')) {
      ++end;
    }

    if ((static_cast<size_t>(end - word) > keyLength) && (word[keyLength] == '=') &&
        !memcmp(word, key, keyLength)) {
      // A key followed by something that is not a number returns the fallback rather than a partial
      // parse.
      uint64_t value = 0;
      for (const char *digit = word + keyLength + 1; digit != end; ++digit) {
        if ((*digit < '0') || (*digit > '9')) {
          return fallback;
        }

        value = (value * 10) + static_cast<uint64_t>(*digit - '0');
      }

      return (word + keyLength + 1 == end) ? fallback : value;
    }

    word = end;
  }

  return fallback;
}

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
