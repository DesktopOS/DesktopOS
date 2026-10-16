/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   C runtime startup
 *   Desktop Kernel Core Component
 **********************************************************/

typedef void (*func_ptr)();

extern func_ptr __init_array_start __attribute__((weak));
extern func_ptr __init_array_end __attribute__((weak));

// Called from startup.S before any C++ code runs.
void __attribute__((used)) __attribute__((section(".init"))) _init() {
  for (func_ptr *p = &__init_array_start; p != &__init_array_end; ++p) {
    (*p)();
  }
}

// Argument every __cxa_atexit call is compiled to pass. A kernel is not a
// shared object and never unloads, so the value is never read.
void *__dso_handle;
