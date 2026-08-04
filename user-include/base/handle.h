/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handles
 *   Desktop Base Library
 **********************************************************/
#pragma once

// handleClose has nothing to add over the system call, so this forwards to the interface rather
// than restating the declaration: the generated stub is the definition, and a second copy here
// would be a comment free to drift from the one that describes the call. The forwarded header is
// also where desktop::Handle and the typed handles are defined, which a program needs to name one
// at all.
//
// It stays a header of its own so that a program includes <base/handle.h> alongside
// <base/console.h> and <base/process.h> without knowing which of the three are wrappers. A call
// that later earns a wrapper -- as write and exit have, both going through the C library so that
// buffered output and atexit handlers survive -- becomes one by changing this file.
#include <base/system/handle.h>
