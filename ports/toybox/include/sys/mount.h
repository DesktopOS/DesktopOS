/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Placeholder for the mount interface
 *   toybox port
 **********************************************************/
#pragma once

// lib/portability.h includes this unconditionally. Mounting here is the namespace asking each
// file system service to probe a volume (services/files.md), not a call a program makes, and no
// command this port builds mounts anything.
