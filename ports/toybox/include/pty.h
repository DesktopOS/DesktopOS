/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Placeholder for the pseudo terminal interface
 *   toybox port
 **********************************************************/
#pragma once

// lib/portability.h includes this on anything that is not macOS or a BSD. There are no pseudo
// terminals: the terminal is a Stream (services/terminal/terminal.capnp) and termios is fiction, so
// no command this port builds opens one.
