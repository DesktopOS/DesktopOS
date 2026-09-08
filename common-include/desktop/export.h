/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Symbol visibility
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// Exports a first-party symbol across shared-library boundaries. Other symbols
// use hidden visibility by default. mlibc exports are selected by a linker version script.
#define Export __attribute__((__visibility__("default")))

// The opposite, for something that would otherwise be exported. The compiler emits references to
// __dso_handle as hidden, so its definition has to be one.
#define Hidden __attribute__((__visibility__("hidden")))
