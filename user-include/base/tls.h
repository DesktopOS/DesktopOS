/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread local storage runtime
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/module.h>
#include <desktop/export.h>

// Internal runtime boundary shared by dynamic startup, object loading and the descriptor
// resolvers. Registration copies metadata and publishes it before object constructors run.
// Allocation and resolution use anonymous pages directly, without malloc or thread-local state.
extern "C" {
Export void __desktop_initializeTls(const desktop::base::Modules *modules);
Export void __desktop_registerTls(const desktop::base::Module *module);
Export void *__desktop_allocateTcb();
Export void *__desktop_tlsAddress(uint64_t index, uint64_t offset);
// Returns an existing block without allocating it, for dl_iterate_phdr.
Export void *__desktop_tlsData(uint64_t index);
// Called after thread-local destructors and allocator teardown; leaves the TCB for pthread_join.
Export void __desktop_releaseTls();

// Within the C library: the thread library's record of a control block __desktop_allocateTcb made,
// kTcbRecordSize bytes aligned to 16 inside the block's allocation, or null for one mlibc's rtld
// made (the static Loader's), which is never freed.
void *__desktop_tcbRecord(void *tcb);
// Frees a control block __desktop_allocateTcb made, with the thread-local storage it still holds,
// and does nothing for any other. Its thread must have stopped, or never started.
void __desktop_releaseTcb(void *tcb);
}

namespace desktop::base {
constexpr size_t kTcbRecordSize = 48;
}
