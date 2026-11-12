/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's terminal line disciplines
 *   toybox port
 **********************************************************/
#pragma once

// stty includes this for the number of line disciplines, the bound on `stty line N`. A
// pseudoterminal here has one, its own (services/terminal.md): tcsetattr() ignores c_line and
// tcgetattr() reports it as zero.
#define NR_LDISCS 1
