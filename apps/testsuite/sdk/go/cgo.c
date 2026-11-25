// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   Go SDK fixture
// *********************************************************

// clang-format off
//go:build cgo
// clang-format on

// The C half of GoFixture's cgo check (cgo.go).

#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "_cgo_export.h"

int fixtureAdd(int a, int b) { return a + b; }

void fixtureCallGo(int n) { fixtureAdded(n); }

static void *callGoFromThread(void *argument) {
  fixtureAdded((int)(intptr_t)argument);
  return NULL;
}

// Starts count threads, each of which calls Go with n, and joins them.
int fixtureCallGoFromThreads(int count, int n) {
  pthread_t threads[16];
  if (count > 16) {
    return -1;
  }
  int started = 0;
  int result = 0;
  for (; started < count; ++started) {
    if (pthread_create(&threads[started], NULL, callGoFromThread, (void *)(intptr_t)n) != 0) {
      result = -1;
      break;
    }
  }
  for (int i = 0; i < started; ++i) {
    if (pthread_join(threads[i], NULL) != 0) {
      result = -1;
    }
  }
  return result;
}

size_t fixtureLength(const char *text) { return strlen(text); }

// Waits up to five seconds for a byte on descriptor; 0 if one arrived.
int fixtureWaitForByte(int descriptor) {
  struct pollfd ready = {.fd = descriptor, .events = POLLIN};
  if (poll(&ready, 1, 5000) != 1) {
    return -1;
  }
  char byte;
  return read(descriptor, &byte, 1) == 1 ? 0 : -1;
}
