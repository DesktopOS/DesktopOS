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
      // A word that names the key and then something that is not a number is the fallback rather
      // than a partial reading of it: half of what was typed is not what was meant.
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
