/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   libsbc, from C++
 *   Desktop Drivers
 **********************************************************/
#pragma once

// sbc.h puts alignas after a member's type, which C allows and Clang's C++ does not. The attribute
// may stand there in both, and lays the structures out alike.
#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>
#define alignas(alignment) __attribute__((aligned(alignment)))
#include <sbc.h>
#undef alignas
