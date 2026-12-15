/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What drm.h takes from Linux's <asm/ioctl.h>
 *   Desktop Test Suite
 **********************************************************/
#pragma once

// A request's direction, size, type and number, as x86-64 and arm64 both encode them.
#define _IOC(direction, type, number, size)                                                        \
  (((direction) << 30) | ((size) << 16) | ((type) << 8) | (number))
#define _IO(type, number) _IOC(0U, type, number, 0)
#define _IOW(type, number, argument) _IOC(1U, type, number, sizeof(argument))
#define _IOR(type, number, argument) _IOC(2U, type, number, sizeof(argument))
#define _IOWR(type, number, argument) _IOC(3U, type, number, sizeof(argument))
