/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the test suite's Linux programs need of Linux
 *   Desktop Test Suite
 **********************************************************/
#pragma once

// For programs built for Linux with no C library, each of one source file that includes this one:
// where they begin, calls to Linux, and how they say what they found. Each defines start().

#include <stddef.h>
#include <stdint.h>

// Linux's numbers for the calls.
#if defined(__x86_64__)
enum {
  kRead = 0,
  kWrite = 1,
  kClose = 3,
  kMmap = 9,
  kMunmap = 11,
  kIoctl = 16,
  kNanosleep = 35,
  kSocket = 41,
  kConnect = 42,
  kSendMessage = 46,
  kReceiveMessage = 47,
  kClone = 56,
  kWait4 = 61,
  kTruncate = 77,
  kExitGroup = 231,
  kOpenat = 257,
  kPpoll = 271,
  kMemoryFile = 319,
};

static long call(long number, long a, long b, long c, long d, long e, long f) {
  long result;
  register long r10 asm("r10") = d;
  register long r8 asm("r8") = e;
  register long r9 asm("r9") = f;
  asm volatile("syscall"
               : "=a"(result)
               : "a"(number), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
               : "rcx", "r11", "memory");
  return result;
}

asm(".globl _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call start\n");
#elif defined(__aarch64__)
enum {
  kIoctl = 29,
  kTruncate = 46,
  kOpenat = 56,
  kClose = 57,
  kRead = 63,
  kWrite = 64,
  kPpoll = 73,
  kExitGroup = 94,
  kNanosleep = 101,
  kSocket = 198,
  kConnect = 203,
  kSendMessage = 211,
  kReceiveMessage = 212,
  kMunmap = 215,
  kClone = 220,
  kMmap = 222,
  kWait4 = 260,
  kMemoryFile = 279,
};

static long call(long number, long a, long b, long c, long d, long e, long f) {
  register long x8 asm("x8") = number;
  register long x0 asm("x0") = a;
  register long x1 asm("x1") = b;
  register long x2 asm("x2") = c;
  register long x3 asm("x3") = d;
  register long x4 asm("x4") = e;
  register long x5 asm("x5") = f;
  asm volatile("svc #0"
               : "+r"(x0)
               : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
               : "memory");
  return x0;
}

asm(".globl _start\n_start:\n  mov x0, sp\n  bl start\n");
#endif

enum {
  kReadWrite = 2,
  kCloseOnExec = 02000000,
  kProtectReadWrite = 3,
  kMapShared = 1,
  kPollIn = 1,
};

// Where the program begins, with what Linux gave it on the stack: the count of its arguments, each
// one and a zero, and each environment variable and a zero.
[[noreturn]] void start(long *stack);

void *memcpy(void *restrict to, const void *restrict from, size_t size) {
  for (size_t at = 0; at < size; ++at) {
    ((volatile uint8_t *)to)[at] = ((const uint8_t *)from)[at];
  }
  return to;
}

void *memset(void *to, int value, size_t size) {
  for (size_t at = 0; at < size; ++at) {
    ((volatile uint8_t *)to)[at] = (uint8_t)value;
  }
  return to;
}

static void say(const char *text) {
  size_t length = 0;
  while (text[length]) {
    ++length;
  }
  call(kWrite, 1, (long)text, (long)length, 0, 0, 0);
}

[[noreturn]] static void leave(int status) {
  for (;;) {
    call(kExitGroup, status, 0, 0, 0, 0, 0);
  }
}

// Says what did not work, with the number that tells how, and ends the program.
[[noreturn]] static void fail(const char *what, long value) {
  char digits[24];
  size_t at = sizeof(digits);
  digits[--at] = 0;
  digits[--at] = '\n';
  unsigned long rest = value < 0 ? -(unsigned long)value : (unsigned long)value;
  do {
    digits[--at] = (char)('0' + rest % 10);
    rest /= 10;
  } while (rest);
  if (value < 0) {
    digits[--at] = '-';
  }
  say(what);
  say(": ");
  say(digits + at);
  leave(1);
}
