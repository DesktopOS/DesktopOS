/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the loader says
 *   Desktop Boot Loader
 **********************************************************/
#include "loader.h"

namespace desktop::efi {
namespace {

// The loader's log, kept until it can be written out. A fixed buffer rather than an allocation, so
// it still works when the reason for logging is a failed allocation.
char BootLog[8192];
uint64_t BootLogUsed;

void put(char c) {
  if (BootLogUsed < sizeof(BootLog)) {
    BootLog[BootLogUsed++] = c;
  }
}

// Calls `out` with each digit of a number in hexadecimal, without leading zeros.
template <class Out> void hexDigits(uint64_t value, Out out) {
  static const char kDigits[] = "0123456789abcdef";
  bool leading = true;
  for (int shift = 60; shift >= 0; shift -= 4) {
    auto digit = static_cast<unsigned>((value >> shift) & 0xf);
    if (digit || !leading || shift == 0) {
      leading = false;
      out(kDigits[digit]);
    }
  }
}
} // namespace

void debug(const char *text) {
  for (; *text; ++text) {
    machineDebugPut(*text);
  }
  machineDebugPut('\n');
}

void debugHex(const char *label, uint64_t value) {
  for (const char *at = label; *at; ++at) {
    machineDebugPut(*at);
  }
  machineDebugPut('=');
  machineDebugPut('0');
  machineDebugPut('x');
  hexDigits(value, machineDebugPut);
  machineDebugPut('\n');
}

void record(const char *text) {
  for (; *text; ++text) {
    put(*text);
  }
}

void recordHex(const char *label, uint64_t value) {
  record(label);
  record("=0x");
  hexDigits(value, put);
  record("\r\n");
}

void recordNumber(uint64_t value) {
  char digits[24];
  unsigned count = 0;
  do {
    digits[count++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value);
  while (count) {
    put(digits[--count]);
  }
}

const char *bootLog(uint64_t &size) {
  size = BootLogUsed;
  return BootLog;
}

void fail(const char16_t *message, const char *debugMessage) {
  debug(debugMessage);
  if (BootServicesLive && System->consoleOut) {
    System->consoleOut->outputString(System->consoleOut, u"\r\nDesktop: ");
    System->consoleOut->outputString(System->consoleOut, message);
    System->consoleOut->outputString(System->consoleOut, u"\r\n");
  }

  machineHalt();
}

void *allocateFor(uint64_t size) {
  void *buffer = nullptr;
  if (Boot->allocatePool(MemoryType::kBootServicesData, size ? size : 1, &buffer) != kSuccess) {
    debugHex("boot: wanted bytes", size);
    fail(u"cannot allocate room to read a file", "boot: AllocatePool failed for a file");
  }

  return buffer;
}
} // namespace desktop::efi
