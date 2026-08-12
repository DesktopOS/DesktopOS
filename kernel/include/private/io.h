/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Input/output support (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <desktop/debug.h>
#include <desktop/io.h>
#include <desktop/object.h>
#include <desktop/runtime.h>
#include <desktop/syncbase.h>
#include <dlfcn.h>
#include <internal/boot.h>
#include <internal/console.h>
#include <internal/io.h>
#include <internal/memory.h>
#include <json/elements.h>
#include <json/reader.h>
#include <link.h>
#define UNW_LOCAL_ONLY
#include <libunwind.h>

namespace desktop::kernel {
typedef boost::intrusive::list<ElfExecutable> ModuleList;

extern json::Object *DriverDatabase;
extern ModuleList Modules;
extern Spinlock ModulesLock;
} // namespace desktop::kernel
