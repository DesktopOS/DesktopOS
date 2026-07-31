/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot and early initialization (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstring>
#include <multiboot2.h>
#include <internal/boot.h>
#include <internal/io.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/runtime.h>
#include <muon/types.h>
