/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory management interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

extern "C" const char unsigned *__map_file(const char *pathname, size_t *size) { return nullptr; }
