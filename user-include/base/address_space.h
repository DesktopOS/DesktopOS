/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address spaces
 *   Desktop Base Library
 **********************************************************/
#pragma once

// addressSpaceCurrent has nothing to add over the system call, so this forwards to the interface
// rather than restating it; see base/handle.h for why a forwarding header is a file of its own.
#include <base/system/address_space.h>
