/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output support (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <dlfcn.h>
#include <link.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <internal/boot.h>
#include <internal/io.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/object.h>
#include <muon/runtime.h>
#include <muon/sync.h>
#define UNW_LOCAL_ONLY
#include <libunwind.h>


namespace Muon::Kernel
{
    typedef boost::intrusive::list<ElfExecutable> ModuleList;

    extern ObjectRef Console;
    extern ModuleList Modules;
    extern Spinlock ModulesLock;
}
