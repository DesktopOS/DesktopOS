/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Backtraces
 *   Desktop Base Library
 **********************************************************/
#include <dlfcn.h>
#include <execinfo.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <unwind.h>

// backtrace() walks the caller's stack with the unwinder the base library carries, by the unwind
// tables every object has, so it works whether or not code keeps frame pointers. Each entry is the
// return address of a frame, as glibc gives them. backtrace_symbols() names each by the object
// holding it and its symbol, from dladdr, which knows only exported symbols:
// "/Desktop/Libraries/libbase.so(symbol+0x1f) [0x7f0012345678]".
namespace {

struct Walk {
  void **frames;
  int capacity;
  int count = 0;
  // The first frame is backtrace() itself, which glibc leaves out.
  bool skipped = false;
};

_Unwind_Reason_Code step(_Unwind_Context *context, void *argument) {
  auto *walk = static_cast<Walk *>(argument);
  if (!walk->skipped) {
    walk->skipped = true;
    return _URC_NO_REASON;
  }
  if (walk->count >= walk->capacity) {
    return _URC_END_OF_STACK;
  }
  auto address = _Unwind_GetIP(context);
  if (!address) {
    return _URC_END_OF_STACK;
  }
  walk->frames[walk->count++] = reinterpret_cast<void *>(address);
  return _URC_NO_REASON;
}

// One frame's description into `line`, which has `size` bytes; returns its length.
int describe(void *frame, char *line, size_t size) {
  Dl_info info{};
  if (!dladdr(frame, &info) || !info.dli_fname) {
    return snprintf(line, size, "[%p]", frame);
  }
  if (info.dli_sname && info.dli_saddr) {
    auto offset = reinterpret_cast<uintptr_t>(frame) - reinterpret_cast<uintptr_t>(info.dli_saddr);
    return snprintf(line, size, "%s(%s+0x%lx) [%p]", info.dli_fname, info.dli_sname,
                    static_cast<unsigned long>(offset), frame);
  }
  auto offset = reinterpret_cast<uintptr_t>(frame) - reinterpret_cast<uintptr_t>(info.dli_fbase);
  return snprintf(line, size, "%s(+0x%lx) [%p]", info.dli_fname, static_cast<unsigned long>(offset),
                  frame);
}
} // namespace

extern "C" {
int backtrace(void **buffer, int size) {
  if (!buffer || size <= 0) {
    return 0;
  }
  Walk walk{buffer, size};
  _Unwind_Backtrace(step, &walk);
  return walk.count;
}

// One allocation holding the array and the strings it points into, as glibc's is, so the caller
// frees it with one free().
char **backtrace_symbols(void *const *buffer, int size) {
  if (!buffer || size <= 0) {
    return nullptr;
  }
  constexpr size_t kLine = 512;
  size_t total = static_cast<size_t>(size) * (sizeof(char *) + kLine);
  auto **lines = static_cast<char **>(malloc(total));
  if (!lines) {
    return nullptr;
  }
  auto *text = reinterpret_cast<char *>(lines + size);
  for (int index = 0; index < size; ++index) {
    lines[index] = text;
    int length = describe(buffer[index], text, kLine);
    text += ((length < 0) ? 0 : ((static_cast<size_t>(length) < kLine) ? length : kLine - 1)) + 1;
  }
  return lines;
}

void backtrace_symbols_fd(void *const *buffer, int size, int descriptor) {
  for (int index = 0; buffer && (index < size); ++index) {
    char line[512];
    int length = describe(buffer[index], line, sizeof(line) - 1);
    if (length < 0) {
      continue;
    }
    size_t used = (static_cast<size_t>(length) < sizeof(line) - 1) ? length : sizeof(line) - 2;
    line[used] = '\n';
    (void)write(descriptor, line, used + 1);
  }
}
}
