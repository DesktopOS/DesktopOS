/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Symbol visibility
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// Exports a first-party symbol across shared-library boundaries. Other symbols
// use hidden visibility by default. mlibc exports are selected by a linker version script.
#define Export __attribute__((__visibility__("default")))

// Hides a symbol that would otherwise be exported. The compiler references __dso_handle as hidden,
// so its definition must be too.
#define Hidden __attribute__((__visibility__("hidden")))
