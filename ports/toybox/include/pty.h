/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Placeholder for the pseudo terminal interface
 *   toybox port
 **********************************************************/
#pragma once

// lib/portability.h includes this on anything that is not macOS or a BSD. There are no pseudo
// terminals: the console is a Stream (services/console/console.capnp) and termios is fiction, so
// no command this port builds opens one.
