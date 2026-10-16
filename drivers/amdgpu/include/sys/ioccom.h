/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ioctl request encoding for DRM's headers
 *   Desktop Drivers
 **********************************************************/
#pragma once

// Mesa's drm.h takes the ioctl request macros from <sys/ioccom.h> on anything but Linux and GNU.
// mlibc keeps them in <sys/ioctl.h>, as glibc does. The native-context protocol only needs drm.h's
// types; tools/mesa-port.py patches the same include in the Mesa port's copy.
#include <sys/ioctl.h>
