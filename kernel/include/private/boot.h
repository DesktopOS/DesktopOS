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
#include <desktop/debug.h>
#include <desktop/io.h>
#include <desktop/runtime.h>
#include <desktop/types.h>
#include <internal/acpi.h>
#include <internal/boot.h>
#include <internal/boot_archive.h>
#include <internal/console.h>
#include <internal/io.h>
#include <internal/kernel.h>
#include <internal/loader.h>
#include <internal/memory.h>
#include <multiboot2.h>
