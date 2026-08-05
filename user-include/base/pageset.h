/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page sets
 *   Desktop Base Library
 **********************************************************/
#pragma once

// The pageset calls have nothing to add over the system calls, so this forwards to the interface
// rather than restating them; see base/handle.h for why a forwarding header is a file of its own.
#include <base/system/pageset.h>
