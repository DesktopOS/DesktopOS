/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Ports
 *   Desktop Base Library
 **********************************************************/
#pragma once

// The port calls have nothing to add over the system calls, so this forwards to the interface
// rather than restating them; see base/handle.h for why a forwarding header is a file of its own.
#include <base/system/port.h>
