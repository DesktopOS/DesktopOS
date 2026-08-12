/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <emmintrin.h>
#include <kernel/debug.h>
#include <kernel/handle_table.h>
#include <kernel/kernel.h>
#include <kernel/object.h>
#include <kernel/process.h>
#include <map>
#include <string>

namespace desktop::kernel {
// The root of the object namespace, which every path is resolved from.
extern ObjectRef Root;
} // namespace desktop::kernel
